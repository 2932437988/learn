# W08 自研零拷贝传输库 · D5 测试报告

> 版本：v0.5-test　·　日期：2026-12-29　·　对应：design.md v0.5-design  
> 验收目标：库能在多进程下稳定跑 30 分钟；gtest 覆盖分配/释放/超时/回收；ASan / TSan / valgrind 全绿。  
> 说明：以下均为 Ubuntu 22.04 虚拟机实测值，复现命令见 §7；未做任何估算或预设绿色结果。

## 1. 测试环境

| 项          | 实测值                                                                                                                                          |
| ---------- | -------------------------------------------------------------------------------------------------------------------------------------------- |
| 操作系统 / 内核  | `Linux yyx-virtual-machine 6.8.0-163-generic #163~22.04.1-Ubuntu SMP PREEMPT_DYNAMIC Thu Dec 10 23:03:08 UTC x86_64 x86_64 x86_64 GNU/Linux` |
| 编译器        | `g++ (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0`                                                                                                |
| GoogleTest | `ii libgtest-dev:amd64 1.11.0-3 amd64 Google's framework for writing C++ tests`                                                              |
| valgrind   | `valgrind-3.18.1`                                                                                                                            |
| 段名与目录      | `/dev/shm/w08d5_*`，工程 `~/yyx/W08-D5`                                                                                                         |
| 负载口径       | 变长消息 `1 + (seq*37) % 4096` 字节，`fill_pattern` 逐字节校验                                                                                           |

## 2. 任务① gtest 覆盖分配 / 释放 / 超时 / 回收

命令：`cd ~/yyx/W08-D5 && ./w08_tests`

实测：8 个用例全部通过（2026-12-29；首版 `W08Reclaim.ReclaimsOldestWhenUnreferenced` 因按物理下标推 `live_seq` 误判，改为 `slot_at(live_seq % kSlotCount)` 后全绿；ASan/TSan/valgrind 三份二进制均跑过同一套 8 用例且全绿）。

| 用例                                                     | 覆盖点                                       | 结果   |
| ------------------------------------------------------ | ----------------------------------------- | ---- |
| `W08Alloc.BasicAndAlignment`                           | 分配：句柄有效、8 字节对齐、`alloc_size`、内容一致、序号推进     | PASS |
| `W08Alloc.RejectsInvalidArgs`                          | 分配：空指针 / 零长度 / 超上限返回 `kInvalidHandle`     | PASS |
| `W08Release.ClearsRefsAndHolderMask`                   | 释放：零拷贝指针、`take` 置位、`release` 清位并归零 `refs` | PASS |
| `W08Timeout.AttachWaitReturnsFalseOnMissingSegment`    | 超时：段不存在时 `attach_wait` 等到超时返回 false       | PASS |
| `W08Timeout.AttachWaitSucceedsWhenSegmentAppearsLater` | 超时：段延迟出现时 `attach_wait` 内成功               | PASS |
| `W08Timeout.TakeRetriesTwiceThenFailsOnFreeSlot`       | 超时：未发布槽 2 次重试后拒绝                          | PASS |
| `W08Reclaim.ReclaimsOldestWhenUnreferenced`            | 回收：`refs=0` 时回收最旧、序号连续、环形回绕内容完好           | PASS |
| `W08Reclaim.BackpressureWhenOldestHeldThenRecovers`    | 回收：最旧被引用时非阻塞背压、归还后恢复                      | PASS |

判据：`[  PASSED  ] 8 tests.`（gtest 全绿，达成）。

## 3. 任务② 多进程长时间压测（≥30 分钟）

- 冒烟：`./stress_check --seconds=10 --subs=2`（先验逻辑）
- 正式：`./stress_check --seconds=1800 --subs=2`（30 分钟，验收口径）

实测（2026-12-29，单生产者 + 2 订阅者）：

| 指标                                                                  | 冒烟（10 s）                                                                     | 正式（1800 s）                                                                   |
| ------------------------------------------------------------------- | ---------------------------------------------------------------------------- | ---------------------------------------------------------------------------- |
| `elapsed_s`（运行时长，须 ≥ 1800）                                          | `10/10`                                                                      | `1800/1800`                                                                  |
| `published` / `consumed`                                            | `5909602` / `11819204`                                                       | `1146392794` / `2292785588`                                                  |
| `backpressure`（非阻塞背压次数，信息项）                                         | `1599233`                                                                    | `205701579`                                                                  |
| `bad`（校验失败，须为 0）                                                    | `0`                                                                          | `0`                                                                          |
| `duration_ok` / `child_ok` / `verify_ok` / `refs_zero` / `drain_ok` | `1 / 1 / 1 / 1 / 1`                                                          | `1 / 1 / 1 / 1 / 1`                                                          |
| `RESULT` 行                                                          | `RESULT: duration_ok=1 child_ok=1 verify_ok=1 refs_zero=1 drain_ok=1 exit=0` | `RESULT: duration_ok=1 child_ok=1 verify_ok=1 refs_zero=1 drain_ok=1 exit=0` |

说明：`consumed = 2 × published`（两个订阅者各逐字节校验一次），`bad=0` 证明 11.46 亿条变长消息在 30 分钟内无覆盖、无错位、无越界；`backpressure` 非零是满速下有界队列与背压持续生效的信息项，不是失败项；`refs_zero=1` 与 `drain_ok=1` 证明停止阶段模型 A 在途账本全部归还、无泄漏的槽引用。

判据：`RESULT: duration_ok=1 child_ok=1 verify_ok=1 refs_zero=1 drain_ok=1 exit=0`（达成）。

## 4. 任务③ ASan / TSan / valgrind 全绿

命令：`./run_sanitizers.sh`（日志 `/tmp/w08_asan.log`、`/tmp/w08_tsan.log`、`/tmp/w08_vg.log`）

实测（2026-12-29，汇总行 `ASAN=0 TSAN=0 VALGRIND=0`）：

| 工具       | 关键判据                                                        | 结果 / 日志摘要                                                                           |
| -------- | ----------------------------------------------------------- | ----------------------------------------------------------------------------------- |
| ASan     | 无 `ERROR: AddressSanitizer` / `Direct leak`，`exit=0`        | `ASAN: exit=0`，无 ERROR/leak 行                                                       |
| TSan     | 无 `WARNING: ThreadSanitizer: data race` / `FATAL:`，`exit=0` | `TSAN: exit=0`，无 WARNING/FATAL 行                                                    |
| valgrind | `ERROR SUMMARY: 0 errors`，`exit=0`                          | `VALGRIND: exit=0`，`ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 0 from 0)` |

> 过程中修掉脚本两处真 bug：汇总行漏 `VALGRIND=$vg_exit`；`--show-leak-kinds=direct,indirect` 非法（官方合法集合 `definite,indirect,possible,reachable`，无 `direct`），改为 `definite,indirect` 后全绿。

## 5. 验证边界（如实记录，避免误判）

- **ASan 不插桩 `/dev/shm` 段内越界**：共享内存不在 ASan redzone 覆盖范围内，它能抓的是进程栈/堆上的数组越界（如 `buf`）；段内 payload 越界由 `w08_shm.hpp::valid_payload` 与 `static_assert` 容量不变量守住。
- **TSan 不插桩跨进程共享内存**：TSan 检测的是进程内线程竞争；本库跨进程同步靠 `__atomic_*` + `flock`，其正确性由 D3/D4 的 `refs`/`holders_mask` 判据与长压测保证。
- **TSan 启动失败 ≠ 数据竞争**：若报 `FATAL: ThreadSanitizer: unexpected memory mapping` 或 `can not mmap the shadow memory` 且 `exit=66`，是运行时未启动（内核 ASLR 与影子内存冲突），用 `setarch "$(uname -m)" -R` 或去掉 `setarch` 重跑，判据看有没有 `WARNING: ThreadSanitizer: data race`。
- **valgrind 只跑单测不跑 30 分钟压测**：valgrind slowdown 约 10~20x，长压测留给非插桩的 `stress_check`，避免工具本身拖慢调度产生伪背压。

## 6. 结论

- 任务① gtest 覆盖分配/释放/超时/回收：**达成**（8/8 PASS）。
- 任务② 多进程 ≥30 分钟压测：**达成**（`elapsed_s=1800/1800`，`published=1146392794`，`consumed=2292785588`，`bad=0`，`refs_zero=1`，`drain_ok=1`，`exit=0`）。
- 任务③ ASan / TSan / valgrind 全绿：**达成**（`ASAN=0 TSAN=0 VALGRIND=0`，`ERROR SUMMARY: 0 errors`）。
- 本周验收「库能在多进程下稳定跑 30 分钟」：**达成**。证据为 §2 8/8 单测、§3 1800 秒 22.93 亿次逐字节校验零坏包与在途引用归零、§4 三项工具全绿。
- 遗留问题与 D6 输入：无阻塞性缺陷；D6 进入 API 冻结、README 示例、可重复 benchmark 脚手架、提交 v0.1。

## 7. 附录 A · 复现命令清单（已执行并采集）

```bash
cd ~/yyx/W08-D5
# 命令 1：采集 §1 测试环境
uname -a
g++ --version | head -1
dpkg -l libgtest-dev | tail -1
valgrind --version

# 命令 2：冒烟（先验逻辑，10 秒）
./stress_check --seconds=10 --subs=2
echo "smoke_exit=$?"

# 命令 3：正式 30 分钟验收（跑满 1800 秒，勿休眠）
./stress_check --seconds=1800 --subs=2
echo "stress_exit=$?"
```

若异常中断，可 `rm -f /dev/shm/w08d5_stress /dev/shm/w08d5_stress_*.lock` 清理残留后重跑。
