# W09-D2 · 载荷与口径说明（v1.0）

> 日期：2026-12-31　·　适用：W09-D3 组 A / D4 组 B / D5 组 C / D6 高负载注入 / D7 周验收
> 基准协议：W09-D1 `protocol.md` v1.1（打点位置、最近秩分位数、吞吐与 CPU 公式、10000 帧、500 预热、5 轮 IQR 离群标记均不变）。本文件只冻结「载荷长什么样、off/on 怎么归组、环境记什么」。

## 1. 帧规格与带宽换算

| 项 | 值 | 来源 |
| --- | --- | --- |
| 分辨率 | 1280 × 720 | 打卡表 W09-D2 任务① |
| 像素格式 | RGB8，3 字节/像素 | 课程典型相机帧，与 `sensor_msgs/msg/Image` 的 `rgb8` 对齐 |
| 有效像素载荷 `payload_size` | `1280 × 720 × 3 = 2,764,800 B` = 2.76 MB（十进制）= 2.6367 MiB | 协议 §2 吞吐公式的唯一分母 |
| 帧头 `FrameHeader` | 40 B（`t_pub` 8 + `seq` 8 + `width/height/channels/pixel_bytes/crc32/reserved` 各 4） | `frame_codec.hpp` |
| 线格式 `wire_bytes` | `40 + 2,764,800 = 2,764,840 B` | 三组 off/on 完全一致 |
| 帧率语义 `fps_hint` | 30 fps（真实相机出帧速率） | 打卡表 W09-D2 任务① |
| 30 fps 对应带宽 | `2,764,800 × 30 / 1e6 = 82.944 MB/s` = `79.10 MiB/s` | 仅作系统能力下限参照，不是压测限速 |
| 压测发帧方式 | **全速发帧，不按 30 fps sleep 限速** | 协议 §3.1 固定 10000 帧，限速率会破坏吞吐与延迟测量 |

**口径提醒**：`payload_size` 列与吞吐公式只记有效像素 `2,764,800 B`，不含 40 B 帧头；off 与 on 的线格式字节数完全相同（`2,764,840 B`），因此两组延迟差异只来自序列化/反序列化的 CPU 工作，不混入「多传字节」的干扰。

## 2. 线格式、打点窗口与 off/on 归组

### 2.1 `serialization=off`

- 发布端：`t_pub = now_ns()` 紧邻 `publish()` 前；`make_header(t_pub, seq)` 后 `build_raw()` 仅拼帧头与像素；前 8 字节即 `t_pub`。
- 订阅端：`take()` 拿到 payload 指针后立刻 `t_sub = now_ns()`；用 `check_pixels()` 逐字节校验。
- 延迟窗口覆盖：内存拷贝 + 跨进程缓存可见性，**传输路径中不存在序列化/反序列化步骤**。

### 2.2 `serialization=on`

- 发布端：`t_pub = now_ns()` 在 `serialize()` **调用之前**；`serialize()` 逐行做可逆 XOR 掩码变换并计算 FNV-1a 校验写入 `crc32`；随后 `publish()`。
- 订阅端：`take()` 后先 `deserialize()` 校验 `crc32` 并逆变换还原像素，还原完成后立刻 `t_sub = now_ns()`。
- 延迟窗口覆盖：序列化 + 传输 + 反序列化，且线格式字节数与 `off` 相同。

### 2.3 三组归组规则（协议 v1.1 澄清，消除 DDS 歧义）

| 组 | 实现 | 序列化发生在哪 | 可测口径 | 对照规则 |
| --- | --- | --- | --- | --- |
| A | ROS 2 默认 DDS，`sensor_msgs/msg/Image` | `publish()` 内部由 DDS 完成，用户侧无法拆出 | 仅 `serialization=on` | 与 C-on 同表对照 |
| B | Fast DDS Shared Memory Transport + 同一 `Image` | 同上，仅传输后端改为 SHM | 仅 `serialization=on` | 与 A、C-on 同表对照 |
| C | 自研 SHM + ROS 2 话题传 handle | 无序列化（off）或显式调用 `frame_codec.hpp`（on） | `off` 与 `on` 均可 | `C-on` 进三组对照；`C-off` 单列为零拷贝下界 |

**硬规则**：`off` 指「传输路径中不存在序列化/反序列化」，不是「用户代码没写序列化」；`on` 指「延迟窗口完整覆盖序列化开始到反序列化结束」，**DDS 内部自动序列化也算 `on`**。A/B 组不得假称 `off`，C-off 不与 A/B 混表。每轮在目录名与 `runN.meta` 显式标记 `serialization=off|on`。

## 3. 三组共享载荷契约

- 固定参数：`frames=10000`、`warmup=500`、`payload_size=2764800`、`wire_bytes=2764840`、`fps_hint=30`。
- 每组 5 轮，每轮独立进程、独立共享内存段名；先 3 轮热身验证脚手架，再 5 轮正式取分布（D3 判据）。
- csv 表头固定 `frame,latency_ns,payload_size`，共 10001 行，`payload_size` 列恒为 `2764800`；`runN.meta` 由 `measure.sh` 生成，含 `status=ok`、`wall_s`、`cpu_user_s`、`cpu_sys_s`、`cpu_pct`、`kernel` 等。
- 像素内容由 `fill_pixels(pixels, kPixelBytes, seq)` 确定性生成，三组一致；接收端用 `check_pixels()` 或 `deserialize()` 的 `crc32` 做逐帧完整性判定，失败即 `bad != 0` 并整轮作废重跑。

## 4. 环境记录规范（对应打卡表任务③）

每轮除 `runN.meta` 外，用 `env_record.sh` 生成一份 `env.txt`，必须包含：

- **消息大小**：`payload_size=2764800`、`frame_header_bytes=40`、`wire_bytes=2764840`、`fps_hint=30`、`bandwidth_at_30fps_mb_s=82.944`。
- **CPU 负载**：`cpu_model`、`cpu_cores`、`loadavg`、`cpu_steal_pct_1s`（1 秒 `/proc/stat` steal 采样）、`cpu_pct`（见 `runN.meta`）。
- **内核版本与工具链**：`kernel=$(uname -srm)`、`kernel_release`、`arch`、`gxx`、`time_bin`、`stress_ng`、`clock_getres_monotonic`。
- D6 注入 `stress-ng` 时另记参数与启动时间；`cpu_steal_pct_1s` 明显高于 0 时，CPU 占用率不能简单解释为「进程忙」。

## 5. 目录契约与文件命名

```text
~/yyx/W09-D2/                 # 本日载荷设计、编解码器、自检与环境记录器
~/yyx/W09-D1/bench/A/off|on/  # D3 组 A（A 无 off，仅 on）
~/yyx/W09-D1/bench/B/on/      # D4 组 B
~/yyx/W09-D1/bench/C/off|on/  # D5 组 C
```

每轮目录内：`run1.csv` ~ `run5.csv`、`run1.meta` ~ `run5.meta`、`env.txt`、`summary.csv`（由 `W09-D1/analyze_bench.py` 生成）。原始文件永久保留，任何一个统计数字都能回算到具体某帧。

## 6. C 组容量核对与 D5 扩容清单（风险前置）

W08-D6 冻结基线 `w08-shm-v0.1` 的布局常量：`kMaxPayload = 4096`、`kDataCapacity = 1 MiB`、`kSlotCount = 64`。本日 2,764,800 B 单帧**远超**两者，v0.1 原样无法承载图像帧；D5 必须基于副本扩容，不得原地改 v0.1：

- 第⓪步按复用纪律 `cp -a ~/yyx/W08-D6/. ~/yyx/W09-D5/` 后只改副本；
- 建议参数：`kSlotCount = 4`、`kMaxPayload = 3145728`（3 MiB）、`kDataCapacity = 33554432`（32 MiB）、`kVersion = 2`（使 `cleanup_stale` 自动清理 v0.1 残留段）；
- 不变式复核：`kSlotCount × kMaxPayload = 12 MiB < 32 MiB`，满足 `w08_shm.hpp` 的 `static_assert`；
- 栈缓冲改堆或 `static`（`benchmark.cpp` 与 `w08_tests.cpp` 里的 `char buf[kMaxPayload]` 在 3 MiB 下会吃掉大部分默认 8 MiB 栈）；
- 扩容后先跑 `w08_tests` 8/8 与一帧 2.76 MB 往返自检，再进入 D5 五轮正式采集。

## 7. 版本纪律

本说明 v1.0 与 `protocol.md` v1.1 绑定。跨组对照期间任何打点位置、分位数算法、载荷尺寸、off/on 归组的变更都必须升版本并**用新口径重跑全部三组**；W08-D6 与 W09-D1 已采的 4096 B 零拷贝基线属于 `serialization=off`，不与本日 2.76 MB `on` 组混算。