# 作品集 #1 · ros2_monitor 代码自查清单（W06-D4）

> 自查对象：`~/yyx/W06-D4/ros2_monitor/`（从 W06-D1 拷贝的副本，原目录保持不动）
> 自查日期：2026-12-18　·　方法：逐维度读源码 + ASan/TSan 动态跑 + clang-tidy 静态查
> 结论口径：**每条写"位置 + 现状 + 判定 + 处置"**；判定只有三种 —— 合格 / 建议改 / 必须改。

## 一、锁粒度

| 项 | 位置 | 现状 | 判定 | 处置 |
| --- | --- | --- | --- | --- |
| 唯一互斥锁的粒度 | `telemetry.hpp:168/189/212`（`merged_mutex_` 定义在 `:468`） | 三路回调各用 `std::lock_guard` 只包住"更新 `merged_` 字段 + 拷贝一份 `TelemetrySnapshot`"这一小段（约 10 行、几个 double + 一个 shared_ptr 赋值），锁内没有 I/O、没有 `spin_some`、没有 Qt 渲染 | 合格 | 保持。别把 `queue_.try_push` 之外的大段逻辑挪进锁内 |
| 跨线程共享状态 | `telemetry.hpp:84-86`（ring 的 `write_`/`read_`/`dropped_`）、`:471-492`（`status_timeout_ms_`/`requested_timeout_ms_`/`started_`/`running_`/`last_*`/`bag_*`/`first_stamp_ns_`/`image_count_`） | 全部 `std::atomic`，无裸共享变量；单生产者单消费者满足 SPSC 前提 | 合格 | 保持。`bag_value_`/`bag_cmd_` 的 release/acquire 配对要在复盘时能讲清 |
| 是否存在"过度加锁" | `telemetry.hpp:167-177` 等三处 `lock_guard` | 三个订阅回调都在同一个 `SingleThreadedExecutor` 线程串行执行（`:446`），彼此不会并发写 `merged_`，这把锁其实是防御性的、当前并非必需 | 建议改（不阻塞交付） | 保留即可（无害），但复盘要能答："为什么单线程还加锁？"答：防御未来换多线程 executor，代价是三个 double 的临界区，可忽略 |
| 锁顺序 / 死锁 | 全文件仅一把 `std::mutex`，无嵌套加锁 | 不存在锁顺序问题 | 合格 | 保持"单锁"设计，别引入第二把锁 |

## 二、异常路径

| 项 | 位置 | 现状 | 判定 | 处置 |
| --- | --- | --- | --- | --- |
| 图像数据防御 | `telemetry.hpp:329-345`（`copyImage`） | 未知编码、宽/高/step 为 0、`data.size() < step*height` 三种情况都返回 `nullptr`；回调 `:205-207` 判空后 `return` | 合格 | 保持。这是"消息字段不可信"的正确姿势 |
| `first_stamp` 非法值 | `telemetry.hpp:310-316`（`noteFirstStamp`） | `ns <= 0` 直接返回，`compare_exchange_strong` 只写一次 | 合格 | 保持 |
| 服务 future 异常 | `telemetry.hpp:427-430`、`:437-440` | `try { fut.get()->... } catch (const std::exception&) {}` —— **空 catch，异常被静默吞掉** | 建议改 | 至少加节流日志：`RCLCPP_WARN_THROTTLE(..., "bag state poll failed: %s", e.what())`。空 catch 让"服务调用失败"完全不可观测 |
| 服务未就绪 | `telemetry.hpp:372/377/385/396/411/423/433`（`service_is_ready()` 判断） | 未就绪时静默 `break`/跳过，无日志 | 建议改 | 启动阶段可打一条 INFO；稳态失败用 throttle WARN，别每次 poll 都刷 |
| `set_parameter` 抛异常 | `telemetry.hpp:450-452`（`spinLoop` 内） | `node_->set_parameter(...)` 在参数回调拒绝时抛异常，无 try-catch，异常冒出 `spinLoop` 导致 executor 线程终止 → 假在线 | 必须改（已修） | 包 try-catch + `RCLCPP_WARN_THROTTLE` 日志，失败即丢弃本次请求不重试；`requested_timeout_ms_` 已被 `exchange(-1)` 复位、catch 里无需再写。成品见 `W06-D4-telemetry-hpp-可直接落盘.hpp` |
| `main()` 顶层异常 | `W06-D1/ros2_monitor/src/main.cpp` 的 `main()` | 无 try-catch | 建议改（4.4 已顺手修） | 加顶层 try-catch 兜底 + 返回非零，避免异常从 main 逸出触发 `std::terminate`。成品见 `W06-D4-main-cpp-可直接落盘.cpp` |

## 三、日志分级

| 项 | 位置 | 现状 | 判定 | 处置 |
| --- | --- | --- | --- | --- |
| 日志总量 | 全工程 `grep -rn 'RCLCPP_\|qWarning\|qDebug'` | **只有 2 处 `qWarning`**（`mainwindow.cpp:127/158`，series 绑轴失败），没有任何 `RCLCPP_INFO/WARN/ERROR` | 建议改 | 关键运行事件应分级可观测 |
| 应有 INFO 的事件 | `telemetry.hpp:135-237`（构造）、`:244-258`（start/stop） | 节点名、三路订阅的 QoS、bag 服务连接状态、executor 线程启停都没有日志 | 建议改 | 启动打一条 INFO：`qosSummary()` 的返回值正好可复用 |
| 应有 throttle WARN 的事件 | `telemetry.hpp:53`（`dropped_++`）、`:427-440`（future 异常）、服务未就绪 | 队列满、服务失败都无日志，只能靠面板 `dropped` 计数事后看 | 建议改 | 高频路径必须节流（`RCLCPP_WARN_THROTTLE` 或 Qt 侧时间戳节流），别每个 tick 刷 |
| 日志级别可控 | 无 | 没有暴露" verbose 开关"，无法在演示时临时开详细日志 | 建议改（加分项） | 用 ROS 参数 `log_level` 或命令行 `--ros-args --log-level` 控制，不必自己造轮子 |

## 四、资源释放

| 项 | 位置 | 现状 | 判定 | 处置 |
| --- | --- | --- | --- | --- |
| executor 线程回收 | `telemetry.hpp:239`（`~RosBridge(){stop();}`）、`:252-258`（`stop`） | `running_=false` → `thread_.join()` → `started_=false`；`joinable()` 判断防止重复 join | 合格 | 保持。这是线程生命周期的正确写法 |
| GUI 关闭路径 | `mainwindow.cpp:198-202`（`closeEvent`） | `timer_.stop()` → `bridge_.stop()` → 基类 `closeEvent`，顺序正确（先停数据源再停线程） | 合格 | 保持 |
| ROS 生命周期 | `main.cpp` 的 `main()` | `rclcpp::init` 与 `rclcpp::shutdown` 配对，`app.exec()` 返回后 shutdown | 合格 | 保持 |
| 图像帧所有权 | `telemetry.hpp:98`（`ImageFramePtr = shared_ptr<const ImageFrame>`）、`mainwindow.cpp:309-330`（`showImage`） | 帧深拷一次后以 `shared_ptr<const>` 跨线程只读共享；`QImage` 借用 `frame->data` 指针，但 `QPixmap::fromImage` 在同一作用域内完成拷贝，帧生命周期覆盖使用期 | 合格 | 保持。别把 `QImage` 存成成员长期持有——那样会悬垂 |
| ROS 对象所有权 | `telemetry.hpp:462-485`（各 `SharedPtr`） | node/订阅/client/callback handle 全是 `SharedPtr`，随 `node_` 析构自动释放，无裸 `new` | 合格 | 保持 |
| 拷贝控制 | `telemetry.hpp:241-242` | 显式 `delete` 拷贝构造和拷贝赋值，防止 `RosBridge` 被误拷贝导致 double-join | 合格 | 保持 |

## 五、动态 / 静态工具结果

| 工具 | 命令 | 结果 | 判据 |
| --- | --- | --- | --- |
| ASan | 见 `run_sanitizers.sh` | 0处（填实测：`clean` / `发现 N 处`） | 日志无 `ERROR: AddressSanitizer`；LSan 关注 `Direct leak`，忽略 Qt 全局缓存的 `still reachable` |
| TSan | 见 `run_sanitizers.sh` | 1 处 `data race`，栈全在 `libQt5Core.so.5`（`QDBusConnection` 线程；读 `memcpy`、写 `QArrayData::allocate`、48B 堆块），无项目帧 → **假阳性，登记忽略**；`Process exited with failure 66` 是 TSan 默认退出码非崩溃 | 判据为"含项目帧的竞争=0"，第三方库假阳性逐条登记理由（依据：LLVM TSan Limitations + Qt 官方定性）；`FATAL: can not mmap the shadow memory` 是 ASLR 问题，去掉 `setarch -R` 重跑；不用 suppressions 凑零 |
| clang-tidy | 见 `run_clang_tidy.sh` | 项目真警告 0 处 / Qt 已知假阳性 1 处 / error 0 处（填实测：警告数） | `grep -c 'warning:' logs/clang-tidy.log` 为 0；**不要靠关掉整个检查族凑零** |

## 六、自查结论（一句话）

- 架构层面（锁粒度、SPSC、资源释放、拷贝控制）：**合格**，没有结构性缺陷。
- 可观测性层面（异常路径、日志分级）：**是主要短板** —— 空 catch + 全工程仅 2 处 `qWarning`，"能跑但出事时查不到"。D6 修复优先处理这两项。
- 唯一"必须改"：`spinLoop` 里 `set_parameter` 的异常未捕获会让 executor 线程静默死亡。
