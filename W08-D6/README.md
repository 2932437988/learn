# W08 自研零拷贝共享内存传输库（v0.1）

单段 POSIX 共享内存、单生产者多消费者、变长消息、跨进程零拷贝。库 API 自 v0.1 冻结，设计契约见 `design.md` §13，完整实测数据见 `test_report.md`。

## 1. 特性与边界

- **三区单段布局**：`Header`（控制面元数据） + `Slot` 数组（有界队列，深度 64） + 数据区（1 MiB 环形字节池，8 字节对齐）。
- **句柄即偏移**：`Handle = kSlotsOffset + index * sizeof(Slot)`，跨进程映射基址不同也可用同一句柄还原同一逻辑字节，段内禁绝对指针。
- **非阻塞背压**：满且最旧槽 `refs != 0` 时 `publish()` 立即返回 `kInvalidHandle`，无 sleep、无等锁；`refs == 0` 时回收最旧并推进数据区读游标。
- **容错**：`attach_wait()` 支持订阅者先于发布者启动；`flock` 存活锁 + `holders_mask` 逐槽代归还，订阅者 `SIGKILL` 后由发布端 `reclaim_dead_subscribers()` 只还死者那一笔；`cleanup_stale()` 按 `magic`/`version` 清理损坏残留段。
- **v0.1 不承诺**：单生产者（多写者需外部互斥或分片）；最多 8 个订阅者；单段固定名字（无 RouDi 服务发现）；不做跨主机网络、序列化与鉴权。

## 2. 文件说明

| 文件 | 作用 |
| --- | --- |
| `w08_shm.hpp` | 布局单一真相源：常量、`Header`/`Slot`、`compute_layout()`、偏移句柄与锁路径公式 |
| `publisher.hpp` | `Publisher`：建段、发布、非阻塞背压、崩溃代归还、残留段清理 |
| `subscriber.hpp` | `Subscriber`：延迟初始化、等待段就绪、2 次重试双检零拷贝读取、引用归还 |
| `example.cpp` | 最小跨进程示例（fork 双进程），一条命令跑通 |
| `benchmark.cpp` | 可重复运行的端到端延迟原始样本采集（csv） |
| `run_benchmark.sh` | 一键编译并跑 3 轮 benchmark，输出 `bench/run1.csv`~`run3.csv` |
| `w08_tests.cpp` | gtest 8 用例（分配 / 释放 / 超时 / 回收） |
| `fault_check.cpp` | 容错测试（先订阅后发布、崩溃代归还、残留段清理、多订阅者压测） |
| `stress_check.cpp` | 多进程长压测（默认 1800 秒，支持 `--seconds` 冒烟） |
| `run_sanitizers.sh` | ASan / TSan / valgrind 三工具自查 |
| `design.md` | 设计文档与 v0.1 API 冻结契约 |
| `test_report.md` | D5 实测报告（环境、8/8 单测、30 分钟压测、三项工具全绿） |

## 3. 快速开始（Ubuntu 22.04）

编译并运行最小示例：

```bash
cd ~/yyx/W08-D6
g++ -std=c++17 -O2 -Wall -Wextra example.cpp -o example -lrt
./example
echo "exit=$?"
```

判据：`RESULT: example_ok=1 exit=0`，并打印 5 条 `child: seq=... size=... zero_copy=1`。示例里父进程 `create()` 建段、子进程 `attach_wait()` 先等段就绪，父进程发布 5 条变长消息，子进程零拷贝读取并逐字节校验后 `release()`。

## 4. API 速查

```cpp
// 发布端（单生产者）
Publisher pub;
pub.create("/w08_demo");                       // 建段/重建段，析构自动 shm_unlink
pub.set_subscriber_count(1);                   // 发布时写入 slot.refs 的初值
Handle h = pub.publish(data, size);            // 成功返回偏移句柄；满且被引用返回 kInvalidHandle（不阻塞）
pub.reclaim_dead_subscribers();                // 可选：flock 探活 + 按 holders_mask 逐槽代归还
Publisher::cleanup_stale("/w08_demo");         // 可选：校验 magic/version 后清理损坏残留段

// 订阅端（延迟初始化，可先于发布端启动）
Subscriber sub;
sub.attach_wait("/w08_demo", 3000);            // 或 attach()，返回 false 时不留半初始化状态
Handle h = 0;
if (sub.next_handle(&h)) {                     // 按本地 read_seq 取下一条可读句柄
  const void* p = nullptr;
  std::uint64_t n = 0;
  if (sub.take(h, &p, &n)) {                   // 零拷贝 + 2 次重试双检；p 直接指向段内 payload
    // 使用 p[0..n)
    sub.release(h);                            // 必须归还：清 holders_mask 位 + refs 减一
    sub.commit_read();                         // 推进本地 read_seq
  }
}
```

约束：`publish` 的 `size` 必须落在 `[1, kMaxPayload=4096]`；`take` 成功后必须配对 `release`，否则 `refs` 不归零会触发背压；每个订阅进程需独立 `Subscriber` 对象（`sub_pids` 登记上限 8）。

## 5. 测试与 benchmark 复现

```bash
# 依赖（Ubuntu 22.04）：libgtest-dev 需自行从 /usr/src/googletest 编译安装
sudo apt install -y libgtest-dev cmake valgrind
cd /usr/src/googletest && sudo cmake -S . -B build && sudo cmake --build build --target install

cd ~/yyx/W08-D6
g++ -std=c++17 -O2 -Wall -Wextra w08_tests.cpp -o w08_tests -lgtest -lgtest_main -pthread -lrt
./w08_tests                                    # 8/8 PASS
g++ -std=c++17 -O2 -Wall -Wextra stress_check.cpp -o stress_check -lrt
./stress_check --seconds=10 --subs=2           # 冒烟
./run_sanitizers.sh                            # ASAN=0 TSAN=0 VALGRIND=0
./run_benchmark.sh                             # 3 轮 × 10000 帧，输出 bench/run*.csv
```

benchmark 只采集原始延迟样本（每帧一行 `frame,latency_ns,payload_size`），统计口径（P50 / P99 / P99.9 / 最大抖动 / 吞吐 / CPU）由 W09-D1 定义，本版本不预设结论。

## 6. 已知实测基线（2026-12-29）

- gtest：`[  PASSED  ] 8 tests.`
- 30 分钟压测：`elapsed_s=1800/1800 published=1146392794 consumed=2292785588 bad=0 drain_ok=1`
- Sanitizer：`ASAN=0 TSAN=0 VALGRIND=0`，`ERROR SUMMARY: 0 errors`
- 环境：Linux 6.8.0-163-generic x86_64 / g++ 11.4.0 / libgtest-dev 1.11.0-3 / valgrind 3.18.1