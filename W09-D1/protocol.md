# W09-D1 · 三组对照基准实验协议（v1.0）

> 版本：v1.0　·　日期：2026-12-30　·　适用：W09-D2 载荷设计 ~ W09-D7 周验收
> 本协议冻结「怎么打点、算什么指标、多少样本、怎么判定异常轮」。D3 组 A（ROS 2 默认 DDS）、D4 组 B（Fast DDS SHM）、D5 组 C（自研共享内存 + 话题传 handle）与 D6 高负载注入必须按同一口径采集；原始数据一律保留，不预设性能结论。

## 1. 测量对象与时钟口径

### 1.1 打点位置与时钟源

- 发布端在调用 `publish()` 前紧邻取 `std::chrono::steady_clock::now()`，转成纳秒写进 payload 前 8 字节，记为 `t_pub`。
- 订阅端在 `take()` 成功、拿到 payload 指针后立刻取 `t_sub`；单帧端到端延迟 `latency_ns = t_sub - t_pub`。
- Linux/libstdc++ 的 `steady_clock` 底层是 `CLOCK_MONOTONIC`，同一台机器跨进程同源、不受 NTP 校时跳变影响；每轮记录 `clock_getres(CLOCK_MONOTONIC, ...)` 的时钟分辨率。
- **禁止**：跨机器比较绝对时间戳；用 `system_clock` 打点；在日志回调里补打点；对同一帧重复打点取平均。

### 1.2 是否含序列化（必须逐轮声明）

| 标记 | `t_pub` 位置 | `t_sub` 位置 | 延迟包含 | 对应实验 |
| --- | --- | --- | --- | --- |
| `serialization=off` | 紧邻 `publish()` 前 | 紧邻 `take()` 后 | `memcpy` + 跨进程缓存可见性，**不含序列化/反序列化** | W08-D6 `benchmark.cpp` 基线、D2 不含序列化组 |
| `serialization=on` | 序列化开始**之前** | 反序列化完成**之后** | 序列化 + 传输 + 反序列化 | D2 含序列化组 |

**硬规则**：`off` 与 `on` 绝不能混进同一张对比表；D2 定载荷表时必须分别列出两组的 `payload_size`、`serialization` 标记与消息结构。若某个实现无法把 `t_pub` 放在序列化前（例如 DDS 内部自动序列化），则该实现只能归入 `off` 口径并显式注明「只测传输层、不含序列化」，不得假称 `on`。

## 2. 指标定义（六个正式指标 + 一个辅指标）

设一轮正式样本为 `L[0..N-1]`（单位纳秒），排序后为 `S[0..N-1]`。

| 指标 | 符号 / 单位 | 精确定义 | 回答什么问题 | 易错点 |
| --- | --- | --- | --- | --- |
| P50 | `p50_ns` / ns | 最近秩法取 `S[ceil(0.50×N)-1]` | 一半帧快于该值，典型延迟 | 不能拿均值代替；均值会被尾部拉高 |
| P99 | `p99_ns` / ns | `S[ceil(0.99×N)-1]` | 每 100 帧约 1 帧超过该值，尾部体验 | 样本量不足 10000 时第 99 百分位只有 100 个点，不稳 |
| P99.9 | `p999_ns` / ns | `S[ceil(0.999×N)-1]` | 每 1000 帧约 1 帧超过该值，长尾厚度 | 必须全量样本，剔除尾部会直接毁掉该指标 |
| 最大抖动 | `max_jitter_ns` / ns | `max(L)`，即本轮最坏单帧端到端延迟 | 与课程「均值 + 最大抖动」口径对齐的峰值 | 不是相邻帧差；样本量越大越可能出现偶发尖峰，故固定 10000 帧 |
| 吞吐 | `throughput_mbps` / MB/s | `N × payload_size / wall_s / 1048576` | 单位时间有效载荷数据量 | `wall_s` 来自外部挂钟计时，不能用延迟倒推；不含帧头/协议开销 |
| CPU 占用率 | `cpu_pct` / % | `(cpu_user_s + cpu_sys_s) / wall_s × 100` | 完成该轮消耗多少 CPU 时间 | 多线程进程可以超过 100%；虚拟机还需另看 steal time |

**辅指标（不替代正式指标）**：相邻帧延迟差最大值 `max_adj_ns = max(|L[i] - L[i-1]|)`，i 从 1 到 N-1。它对应网络 RFC 3550 风格的「到达间隔抖动」，用于区分「整体变慢」与「突发跳变」；报告里必须标注它是辅指标，避免与本协议定义的「最大抖动」混淆。

### 2.1 分位数算法固定为最近秩法

`idx = ceil(p × N) - 1`（0-based 下标）。N = 10000 时：P50 取第 5000 小、P99 取第 9900 小、P99.9 取第 9990 小（均按 1-based 序号描述）。不用线性插值法，因为不同组别、不同轮次必须用同一算法才能得到可比数字；若改用其他算法，必须升协议版本并重算全部旧数据。

## 3. 样本量、预热与目录契约

### 3.1 固定参数（对齐 D1 打卡判据）

- **预热轮次**：`warmup = 500` 帧，照常发布、消费、校验，但不写 csv，让页表、CPU 缓存与调度进入稳态。
- **正式样本量**：`frames = 10000` 帧（满足「不少于 10000 帧」），每轮固定不变。
- **默认载荷**：`payload = 4096` 字节（W08-D6 基线）；D2 定载荷表后，同组 5 轮必须用同一 `payload_size` 与同一 `serialization` 标记。
- **重复轮次**：每组 5 轮，每轮独立进程、独立共享内存段名，避免残留段影响后续轮次；先跑 3 轮热身验证脚手架，再用 5 轮正式取分布（D3 判据）。

### 3.2 原始 csv 契约（与 W08-D6 `benchmark.cpp` 完全一致）

表头固定为 `frame,latency_ns,payload_size`，共 `frames + 1` 行（含表头）。`frame` 必须从 `0` 连续递增到 `frames - 1`，`latency_ns > 0`，`payload_size` 在同一轮内恒定。任何不满足的轮次判为数据完整性失败，整轮作废重跑，不得「顺手修一下 csv」。

### 3.3 meta 侧车文件契约

每轮在同目录写 `runN.meta`，键为 `key=value`：

```text
status=ok
command=./benchmark --frames=10000 --warmup=500 --payload=4096 --output=bench/run1.csv
frames=10000
csv_lines=10001
wall_s=0.412345
cpu_user_s=0.180000
cpu_sys_s=0.120000
cpu_pct=72.81
max_rss_kb=3456
kernel=Linux 6.8.0-163-generic x86_64
date=2026-12-30T20:00:00+08:00
```

`wall_s` / `cpu_user_s` / `cpu_sys_s` / `max_rss_kb` 由 `measure.sh` 调用 `/usr/bin/time -f '%e %U %S %M'` 采集，不手填。缺 meta 时分析器把吞吐与 CPU 输出 `NA`，**禁止用延迟样本反推吞吐**。

## 4. 异常值处理：先判完整性，再标统计离群

1. **数据完整性失败 → 整轮作废重跑**（不是统计剔除）：`status != ok`、`csv_lines != frames + 1`、`frame` 不连续、`payload_size` 不恒定、采集程序报 `bad != 0` 或 `drain_ok != 0`。作废轮不得进入任何汇总。
2. **样本级不剔除**：所有合法样本全部进入 P50 / P99 / P99.9 / 最大抖动统计。P99.9 与最大抖动本来就是度量长尾，删掉尖峰等于自毁指标。
3. **轮次级离群标记（D3「剔除异常值」的可证伪实现）**：对 5 轮的 `p99_ns` 计算四分位距 `IQR = Q3 - Q1`（Q1、Q3 同样用最近秩法），落在 `[Q1 - 1.5×IQR, Q3 + 1.5×IQR]` 之外的轮标记为 `outlier=1`。报告时**同时给出全 5 轮与剔除离群轮后的中位数**，绝不静默删数据；若 5 轮中出现离群轮，先排查宿主负载再决定是否重跑整组。
4. **汇总方式**：5 轮统计报「中位数 + [min, max] 范围」，不报单轮均值代替分布；原始 5 份 csv 与 5 份 meta 全部保存。

## 5. 一键复现与判据

```bash
# 依赖：Ubuntu 22.04 自带 python3；/usr/bin/time 若缺失先装 time 包
command -v /usr/bin/time || sudo apt install -y time

# 单轮采集（以 W08-D6 的 C 组基线为例；包装器不修改被测程序）
cd ~/yyx/W08-D6
mkdir -p ~/yyx/W09-D1/bench/C
~/yyx/W09-D1/measure.sh ~/yyx/W09-D1/bench/C/run1.meta \
  ~/yyx/W09-D1/bench/C/run1.csv 10000 -- \
  ./benchmark --frames=10000 --warmup=500 --payload=4096 \
              --output="$HOME/yyx/W09-D1/bench/C/run1.csv"

# 汇总分析（输出每轮指标 + summary.csv）
python3 ~/yyx/W09-D1/analyze_bench.py ~/yyx/W09-D1/bench/C
```

> 注意：命令行参数里的 `--output=~/...` **不会**被 bash 展开波浪号（波浪号只在词首或赋值等号后展开），会原样创建名为 `~` 的目录；必须用 `"$HOME/..."` 或相对路径。

判据：`measure.sh` 输出 `MEASURE: status=0 ... csv_lines=10001/10001`，meta 含 `status=ok`；`analyze_bench.py` 每轮 `count=10000`、`outlier` 列合法，生成 `summary.csv`；对 W08-D6 原有 3 轮无 meta 的 csv 直接跑分析器时应输出 `throughput_mbps=NA cpu_pct=NA`，不编造数字。

## 6. 环境与观测干扰控制

- 每轮记录：`uname -srm`（内核/架构）、`lscpu` 型号与核数、g++ 版本、`date -Is`、宿主同时运行的重负载进程。D6 注入 `stress-ng` 时另记参数与启动时间。
- **观测不干扰**：测量期间不跑 `ros2 topic echo`、不开图形曲线、不附加会改变调度或内存路径的调试工具；`top -H` 与 `perf stat -p` 只读计数器可在独立复现轮做归因，不与正式 5 轮混用。
- 虚拟机必须记录 `steal time`（`top` 的 `st` 列或 `/proc/stat` 的 steal 字段）：CPU 占用率接近 100% 但吞吐上不去时，`st` 是虚拟机被宿主抢占的直接证据，不能把这部分算成「进程忙」。

## 7. 版本与变更纪律

v1.0 冻结上述打点位置、分位数算法、吞吐与 CPU 公式、样本量、预热与异常轮规则。跨组对照期间任何口径变更都必须升协议版本、写清差异，并**用新口径重跑全部三组**，旧数据不得与新数据混算；原始 csv 与 meta 永久保留，保证任何一个数字都能回算到具体某帧。