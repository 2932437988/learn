# W08 自研零拷贝传输库 · 设计文档（design.md）

> 版本：v0.1-frozen　·　日期：2026-12-29　·　状态：D1 布局冻结 + D2 发布端 + D3 订阅端 + D4 容错 + D5 测试通过 + D6 API 冻结（v0.1）
> 目标：单段共享内存、多进程、零拷贝、变长消息；本周验收「库能在多进程下稳定跑 30 分钟」。
> 设计依据：W07-D1~D6 已跑通的 10 条边界 + iceoryx classic `ChunkHeader` 设计文档（`IOX_C_CHUNK_DEFAULT_USER_PAYLOAD_ALIGNMENT = 8`、段内禁绝对指针、相对偏移 `userPayloadOffset`）+ W07-D4 `flock` 存活检测与中心账本代归还。

## 1. 设计目标与非目标

- **目标**：一个进程写、多个进程读；payload 在共享内存里零拷贝直达；支持变长消息；跨进程地址不同仍安全；异常退出可恢复。
- **非目标（本阶段不做）**：跨主机网络传输、序列化格式、服务发现守护进程（D1 用单段 + 固定名字，不做 RouDi）、加密鉴权。
- **故障模型**：读者可能比写者慢（背压）、可能晚启动、可能 `SIGKILL` 崩溃；写者可能先于读者启动。

## 2. 关键不变量（三条，必须全程守住）

1. **段内只有相对偏移，没有绝对指针**：所有跨进程结构体满足 `static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>)` 且不含任何裸指针成员；句柄就是相对段首的字节偏移。**原子字段用裸定长整数承载 + `__atomic_*` 内置函数访问**，不放 `std::atomic` 对象——后者的拷贝构造被删除，会使结构体不满足 `trivially_copyable`（与 iceoryx `ChunkHeader` 全用裸整数一致）。
2. **控制面与数据面分离**：header + slot 数组是控制面（元数据、序号、引用计数）；数据区是数据面（payload），读写 payload 不碰控制面锁。
3. **账本与归还者严格一致**：每个 slot 的 `refs` 等于「当前正在读它的存活订阅者数」，只有 `refs` 归零才允许复用；进程死后由中心账本按 `holders_mask` 逐 slot `fetch_sub(1)` 代归还，绝不整槽清零。

## 3. 段布局：header / slot 数组 / 数据区

单段共享内存（`/dev/shm/w08_shm`，自检按场景用不同名字），从段首开始依次三区，**每区起始都是对齐边界**。所有偏移都是相对段首的 `std::uint64_t` 字节数。

```text
偏移 0
┌──────────────────────────────────────────────────────────────┐
│ Region 0 · Header        [0, kSlotsOffset)                   │  magic/version/段大小/三区偏移/序号/首句柄/环形游标/订阅者登记表
├──────────────────────────────────────────────────────────────┤
│ Region 1 · Slot 数组     [kSlotsOffset, kDataOffset)         │  kSlotCount 个定长 Slot 描述符
├──────────────────────────────────────────────────────────────┤
│ Region 2 · 数据区        [kDataOffset, kTotalSize)           │  变长 payload 环形字节池，按 kAlign=8 对齐切分
└──────────────────────────────────────────────────────────────┘
偏移 kTotalSize（= 页大小整数倍）
```

### 3.1 常量与对齐规则

```cpp
inline constexpr std::uint64_t kAlign         = 8;      // 用户载荷对齐（对齐 iceoryx 默认 8）
inline constexpr std::uint64_t kCacheLine     = 64;     // 隔离易变原子字段，防伪共享
inline constexpr std::uint64_t kSlotCount     = 64;     // slot 描述符个数（有界队列深度）
inline constexpr std::uint64_t kMaxPayload    = 4096;   // 单条消息 payload 上限
inline constexpr std::uint64_t kDataCapacity  = 1u << 20;  // 数据区 1 MiB
inline constexpr std::uint32_t kMagic         = 0x57303853;  // "W08S"
inline constexpr std::uint32_t kVersion       = 1;
inline constexpr std::uint64_t kInvalidHandle = 0;     // 0 恒不可能是有效 slot 偏移（>= kSlotsOffset > 0）
inline constexpr std::uint32_t kMaxSubscribers = 8;    // D4 新增：订阅者登记上限（holders_mask 位宽）

// 容量不变量：在途所有 slot 的最大载荷之和 < 数据区容量
static_assert(kSlotCount * kMaxPayload < kDataCapacity,
              "data capacity must exceed max in-flight payload");
static_assert(kMaxSubscribers <= 32, "holders_mask is a 32-bit bitmap");

constexpr std::uint64_t align_up(std::uint64_t n, std::uint64_t a) noexcept {
  return (n + a - 1) / a * a;
}
```

- **对齐规则 R1**：任何 payload 在数据区的起始偏移必须是 `kAlign` 的整数倍。
- **对齐规则 R2**：每条消息占用 `alloc_size = align_up(payload_size, kAlign)` 字节；`payload_size ∈ [1, kMaxPayload]`。
- **对齐规则 R3**：header 与 slot 数组起点按 `kCacheLine` 对齐；数据区起点按 `kAlign` 对齐；`kTotalSize` 按页大小向上取整，保证 `ftruncate` 长度落整页、无 SIGBUS。
- **容量不变量**：`kSlotCount * kMaxPayload = 64 * 4096 = 256 KiB < 1 MiB = kDataCapacity`。它保证「在途数据永不超过数据区容量」，因此环形回绕时写入区必在空闲区（证明见 §5），且「超容量」总是由 slot 数组深度 `kSlotCount` 先触发，数据区不会比 slot 数组更紧。

### 3.2 三区偏移计算（唯一公式，禁止各处手写常量）

```cpp
const std::uint64_t kHeaderSize    = align_up(sizeof(Header), kCacheLine);
const std::uint64_t kSlotsOffset   = kHeaderSize;
const std::uint64_t kSlotArraySize = kSlotCount * sizeof(Slot);
const std::uint64_t kDataOffset    = align_up(kSlotsOffset + kSlotArraySize, kAlign);
const std::uint64_t kTotalSize     = align_up(kDataOffset + kDataCapacity, page_size);
```

**不变量**：`0 < kHeaderSize == kSlotsOffset < kDataOffset < kTotalSize`，且三区两两不重叠。父子进程用同一套公式算出的偏移逐字节一致（公式只依赖常量与 `sizeof`，不依赖映射基址）。集中到 `w08_shm.hpp::compute_layout(page)` 唯一实现；D3/D4 增字段后 `sizeof(Header)`/`sizeof(Slot)` 变化由公式自动重算，父子仍一致。

### 3.3 Header（控制面全局元数据）

相对 D1 **保留全部原有字段**，D2 新增 `data_write` / `data_read` / `subscriber_count` / `reserved`，D4 再**新增** `sub_pids[kMaxSubscribers]`：

```cpp
struct alignas(64) Header {
  std::uint32_t magic{kMagic};
  std::uint32_t version{kVersion};
  std::uint64_t total_size{0};
  std::uint64_t slots_offset{0};
  std::uint64_t data_offset{0};
  std::uint64_t data_capacity{kDataCapacity};
  std::uint64_t slot_count{kSlotCount};
  std::uint64_t align{kAlign};
  std::uint64_t first_handle{kInvalidHandle};
  alignas(64) std::uint64_t publish_seq{0};  // 已发布序号（下一条将用 seq）
  alignas(64) std::uint64_t reclaim_seq{0};  // 已回收序号（最旧未回收 seq）
  // D2 新增：
  std::uint64_t data_write{0};          // 数据区写游标（相对段首偏移）
  std::uint64_t data_read{0};           // 数据区读游标（最旧在途 payload 起点）
  std::uint32_t subscriber_count{0};    // 发布时写入 slot.refs 的初值
  std::uint32_t reserved{0};
  // D4 新增：订阅者注册表（下标 = sub_index，值 = 订阅者 pid，0 表示空位）
  std::uint32_t sub_pids[kMaxSubscribers]{};
};
static_assert(std::is_trivially_copyable_v<Header> && std::is_standard_layout_v<Header>);
```

- `publish_seq` / `reclaim_seq` 均为裸 `uint64_t`，跨进程原子访存用 `__atomic_*`；`in_flight = publish_seq - reclaim_seq <= kSlotCount` 恒为有界。
- `first_handle` 用 `__atomic_store_n(..., __ATOMIC_RELEASE)` 发布；订阅端完整句柄通道为 `Subscriber::next_handle()` 与 `first_handle`。
- `sub_pids[i]` 由订阅者 `attach()` 时 CAS 抢占（0 → `getpid()`），`sub_index = i` 即该订阅者在 `Slot::holders_mask` 中的位号；退登记时写回 0。发布端 `reclaim_dead_subscribers()` 扫描它做崩溃探活。

### 3.4 Slot 描述符（D4 在 D1 基础上新增 `holders_mask` / `pad2`）

```cpp
enum class SlotState : std::uint32_t { kFree = 0, kPublished = 1 };

struct Slot {
  std::uint32_t state{static_cast<std::uint32_t>(SlotState::kFree)};
  std::uint32_t pad0{0};
  std::uint32_t refs{0};
  std::uint32_t pad1{0};
  std::uint64_t seq{0};
  std::uint64_t payload_offset{0};
  std::uint64_t payload_size{0};
  std::uint64_t alloc_size{0};
  // D4 新增：位 i = 1 表示登记槽位 i 的订阅者 take 了本条但未 release（崩溃代归还依据）
  std::uint32_t holders_mask{0};
  std::uint32_t pad2{0};
};
static_assert(std::is_trivially_copyable_v<Slot> && std::is_standard_layout_v<Slot>);
```

- `state` / `refs` / `holders_mask` 为裸整数，`__atomic_*` 访问；`take` 置位 `holders_mask |= (1u << sub_index)`、`release` 清位并 `refs` 减一；崩溃代归还按位精准减 `refs`，绝不整槽清零。
- 新建段的 slot 数组由 `ftruncate` 全零页初始化（`state = kFree`、`refs = 0`、`holders_mask = 0`）。

## 4. 句柄：为什么是偏移量而不是指针

**Handle 定义**：`using Handle = std::uint64_t;`，取值 = 某个 Slot 描述符**相对段首的字节偏移**，`kSlotsOffset + index * sizeof(Slot)`。有效句柄恒 `>= kSlotsOffset > 0`，故 `kInvalidHandle = 0` 不与任何有效槽冲突。

**跨进程还原**（任一进程，映射基址为 `base`）：

```cpp
Slot*       slot    = reinterpret_cast<Slot*>(base + handle);
const void* payload = reinterpret_cast<const void*>(base + __atomic_load_n(&slot->payload_offset, __ATOMIC_ACQUIRE));
```

A 用 `base_A + off`、B 用 `base_B + off`，各自落到自己地址空间里的同一逻辑字节 → 零拷贝且安全。

## 5. 数据区环形复用与最旧回收

数据区 `[kDataOffset, kDataOffset + kDataCapacity)` 是**严格 FIFO 的环形字节池**：分配按 `seq` 递增顺序、回收也按 `seq` 递增顺序，因此存活载荷恰占环形区间 `[data_read, data_write)`，两者同序推进。

1. `publish(size)`：`alloc_size = align_up(size, kAlign)`，取 `seq = publish_seq`、`idx = seq % kSlotCount`。
2. 若 `slot_at(idx)->state == kPublished`（即 `in_flight == kSlotCount`，该槽正是最旧在途消息 seq - kSlotCount）：
   - 若 `refs != 0`：有存活订阅者未归还 → **立即返回 `kInvalidHandle`（背压，不阻塞）**；
   - 若 `refs == 0`：`data_read = wrap_data(data_read, slot->alloc_size)`，置 `state = kFree`，`reclaim_seq = seq - kSlotCount + 1`。
3. 若 `data_write + alloc_size > kDataOffset + kDataCapacity`，令 `data_write = kDataOffset`（回绕）；在 `data_write` 处 `memcpy` 写入 payload。
4. 填 `payload_offset / payload_size / alloc_size / seq`，`holders_mask = 0`，`refs = subscriber_count`，`__atomic_store_n(&slot->state, kPublished, __ATOMIC_RELEASE)`。
5. `data_write = wrap_data(off, alloc_size)`；`__atomic_store_n(&hdr->first_handle, handle, __ATOMIC_RELEASE)`；`__atomic_store_n(&hdr->publish_seq, seq + 1, __ATOMIC_RELEASE)` 作为发布点。返回 `handle`。

**回绕安全性证明**：设 `C = kDataCapacity`，`W = data_write - kDataOffset`，`R = data_read - kDataOffset`。在途字节 `live = (W - R + C) % C <= kSlotCount * kMaxPayload < C`，故空闲 `>= C - 256 KiB = 768 KiB`。触发回绕时 `W` 距 `C` 不足 `alloc_size <= 4096`；由 `live <= 256 KiB` 推得 `R >= W - 256 KiB + C`（或对称情形），总之 `R` 距 `kDataOffset` 至少 `768 KiB`，于是 `[kDataOffset, kDataOffset + alloc_size)` 必落在空闲区 `[W, R)` 内，回绕绝不覆盖存活载荷。这条证明是「改小 `kDataCapacity` 会踩数据」的边界所在。

**内部碎片**：每条形如 `alloc_size - payload_size <= kAlign - 1 = 7` 字节，可量化。

## 6. 把 W07 的三条设计落到本库

| W07 得来的设计 | 本库落点 | 可证伪判据 |
| --- | --- | --- |
| ① 可重定位静态约束（`ZeroCopySend` / `offset_ptr`） | `static_assert(is_trivially_copyable)` + 句柄即偏移、`payload_offset` 即偏移 | `publisher_check` / `subscriber_check` 父子不同基址读回同一 payload |
| ② 控制面/数据面分离 + 引用计数归零回收 | §3 三区布局、`Slot::refs`、`state` release/acquire | `refs == 0` 才回收（D2 背压判据 / D3 `refs_ok` / D4 `multi_sub_ok`） |
| ③ 中心账本 + 死亡代归还 | §2 不变量 3 + §3.3 `sub_pids` + §3.4 `holders_mask`：谁建段谁持账本，只按位逐 slot `fetch_sub(1)` | 订阅者 `SIGKILL` 后 `flock` 检测、逐槽代归还（D4 `crash_reclaim_ok`） |

## 7. 为 D2~D6 预留/实现的 API 契约

```cpp
// D2 已实现（publisher.hpp）
Handle publish(const void* data, std::uint64_t size);   // 成功返回句柄；满且被引用/非法参数返回 kInvalidHandle，绝不阻塞
// D3 已实现（subscriber.hpp）
bool   attach(const char* name);                        // 延迟初始化 + 登记 + 持 flock 存活锁
bool   take(Handle h, const void** out_data, std::uint64_t* out_size);  // 零拷贝 + 2 次重试双检 + 置位 holders_mask，不增 refs
void   release(Handle h);                               // 清 holders_mask 位 + __atomic_fetch_sub(refs, 1, ACQ_REL)
bool   next_handle(Handle* out_handle);                 // 按本地 read_seq 取下一条可读句柄（跳过已回收）
void   commit_read();                                   // 与 release 配套，推进本地 read_seq
// D4 已实现
bool   Subscriber::attach_wait(const char* name, uint32_t timeout_ms);  // 轮询等待段就绪（先订阅后发布）
uint32_t Publisher::reclaim_dead_subscribers();         // flock 探活 + 按 holders_mask 逐槽代归还 + 清登记表
bool   Publisher::cleanup_stale(const char* name);      // 按 magic/version 校验后清理损坏残留段
// D5 已实现（见 §12）
// D6 冻结上述全部 API（见 §13）+ README 示例 + benchmark 脚手架 + 提交 v0.1
```

> **契约沿革**：D3 修正 D1/D2「take 增 refs」注释冲突，统一为模型 A（发布预置 `refs = subscriber_count` + 读完归还一次）。D4 在此基础上让 `refs` 的「归还者」可被崩溃检测精准定位（`holders_mask`），不破坏模型 A。

## 8. 边界清单（对齐本周验收「多进程稳定跑 30 分钟」）

1. 段布局三区不重叠、偏移公式父子一致（§3）。
2. 句柄是偏移、跨进程不同基址仍正确（§4）。
3. 变长载荷 8 字节对齐、不越界、不重叠（§5）。
4. 订阅者先于发布者启动：`attach_wait` 轮询等待段就绪（**D4 已落地**）。
5. 发布者先于订阅者启动：晚启动游标只读最新或回看历史（D4 `next_handle` 从 `reclaim_seq` 起读）。
6. 慢订阅者：`refs` 不归零 → 背压或回收最旧（D2 已实现背压即返回，**不阻塞**）。
7. 订阅者崩溃：`flock` 探活 + `holders_mask` 逐槽代归还（**D4 已落地**）。
8. 残留段清理：进程退出前 `shm_unlink`，异常残留按 `magic/version` 校验后清理（**D4 已落地**）。
9. 多订阅者 + 变长载荷长时间压测不泄漏、不踩数据（D4 `multi_sub_ok` 单次压测；≥30 分钟在 D5）。
10. 段内结构可重定位，`static_assert` 守住（§2 不变量 1）。

## 9. D2 发布端实现契约（D2 已落地）

- **有界队列**：深度恒为 `kSlotCount`，在途消息 `in_flight = publish_seq - reclaim_seq <= kSlotCount`，内存与延迟上界确定。
- **回收最旧 vs 背压**：队列满时看最旧槽的 `refs`——`refs == 0` 则回收最旧；`refs != 0` 则立即返回 `kInvalidHandle`（背压），无 sleep、无等锁、无阻塞等待。
- **发布点**：`__atomic_store_n(&hdr->publish_seq, seq + 1, __ATOMIC_RELEASE)` 是唯一的可见性分界。
- **单生产者假设**：D2 只有一个写进程改 `publish_seq` / `data_write`；多写者需额外互斥或分片（D5/D6 评估）。

## 10. D3 订阅端实现契约（D3 已落地）

- **延迟初始化**：`Subscriber` 构造不占 fd、不 mmap；首次 `attach(name)` 才映射并校验五字段。
- **引用计数模型 A**：`take` 只读不增 `refs`、`release` 归还一次，归还 release 侧与发布者 acquire 读 `refs` 构成 happens-before。
- **2 次重试策略（乐观读 + acquire 双检）**：`take` 最多 2 次，双检确认窗口内未回收/覆写，零拷贝返回 `base + off`。
- **句柄获取通道**：`next_handle` 用本地 `read_seq` 推算句柄，跳过已回收；`take` + `release` + `commit_read` 三步配套。

## 11. D4 容错实现契约（本日新增）

- **先订阅后发布（§8.4）**：`Subscriber::attach_wait(name, timeout_ms)` 以 1 ms 间隔轮询 `attach()` 直到段就绪或超时。`attach()` 失败时不留半初始化状态（fd/mmap 关闭回滚），可安全反复重试。
- **存活登记与 flock 探活（§8.7）**：订阅者 `attach()` 成功后在 `Header::sub_pids[]` 用 `__atomic_compare_exchange_n` 抢占空位得 `sub_index`，并打开 `/dev/shm/<段名>_<pid>.lock` 持 `flock(LOCK_EX)`。`flock` 锁随进程（含 `SIGKILL`）死亡由内核自动释放；发布端 `probe_subscriber_lock` 用 `open` + `flock(LOCK_EX | LOCK_NB)` 试探：抢到锁（或无锁文件）= 已死，EWOULDBLOCK = 存活。用 `flock` 而非 `kill(pid,0)`，避免 PID 复用误判，与 W07-D4 一致。
- **逐槽代归还，绝不整槽清零**：`take()` 置位 `holders_mask |= (1u << sub_index)`，`release()` 清位并 `refs` 减一。`reclaim_dead_subscribers()` 对每个已死 `sub_pids[i]`，只遍历 `holders_mask` 含位 `i` 的槽做 `__atomic_fetch_sub(&refs, 1, ACQ_REL)` 并清该位，然后清 `sub_pids[i]` 与锁文件。这保证「账本与归还者严格一致」（§2 不变量 3）：存活订阅者欠的那一笔绝不被误减。
- **残留段清理（§8.8）**：正常退出由 `~Publisher`（`created_=true`）`shm_unlink`；异常残留由 `Publisher::cleanup_stale(name)` 只读映射第一页校验 `magic`/`version`，不匹配则 `shm_unlink`，合法段不动（避免误删活跃段）。
- **多订阅者与变长压测（§8.9）**：发布前 `set_subscriber_count(N)` 必须等于登记订阅者数；`fault_check` 用 2 订阅者对照（A 正常归还、B `SIGKILL` 崩溃）验代归还只回收 B，再用 3 订阅者 × 40 条变长载荷验每订阅者读全、`refs`/`holders_mask` 归零。≥30 分钟长压测在 D5。

## 12. D5 测试契约（本日新增）

- **gtest 单元测试（`w08_tests.cpp`）**：8 个用例覆盖分配（有效句柄/对齐/非法参数）、释放（零拷贝 + `take` 置位 + `release` 清位归零）、超时（`attach_wait` 缺段返回 false / 段延迟出现成功 / `take` 对未发布槽 2 次重试拒绝）、回收（`refs=0` 回收最旧并环形回绕 / 最旧被引用时非阻塞背压、归还后恢复）。每个用例用独立段名，析构自动 `shm_unlink`，互不串扰。
- **多进程长压测（`stress_check.cpp`）**：单生产者 + N 订阅者，变长载荷 `1 + (seq*37) % kMaxPayload`，按 `seq` 生成/校验 pattern；`--seconds=1800 --subs=2` 为 30 分钟验收口径，`--seconds=10` 供冒烟。停止时先 drain 等所有在途消息被全部订阅者 `take+release`（`refs`/`holders_mask` 归零，避免模型 A 下最后几条无人归还致 `refs_zero` 假失败），再 `SIGTERM` 置停止标志走 `~Subscriber` 退登记/清锁文件；订阅者用匿名管道回报统计。判据 `duration_ok=1 child_ok=1 verify_ok=1 refs_zero=1 drain_ok=1 exit=0`。
- **Sanitizer 自查（`run_sanitizers.sh`）**：ASan `-fsanitize=address` 检栈/堆越界与直接泄漏；TSan `-fsanitize=thread` 检进程内线程竞争，命令用 `setarch "$(uname -m)" -R` 绕过 Linux 6.6+ ASLR 与影子内存冲突（报 `can not mmap the shadow memory` 则去掉 `setarch` 重跑，以日志判据为准）；valgrind `--leak-check=full --error-exitcode=99` 只跑单测不跑 30 分钟压测。验证边界见 `test_report.md` §5：ASan 不插桩 shm 段内越界、TSan 不插桩跨进程共享内存，跨进程正确性由 `__atomic_*` + `flock` + D3/D4 判据与长压测共同保证。

## 13. D6 API 冻结与 v0.1 发布契约（本日新增）

### 13.1 冻结范围（v0.1 公开 API）

以下符号自 v0.1 起冻结，**签名、语义、返回值、内存序与段布局常量均不得破坏性变更**；`w08_shm.hpp` / `publisher.hpp` / `subscriber.hpp` 与 D5 逐字节一致（md5 可验）：

```cpp
// w08_shm.hpp：布局单一真相源
constexpr kAlign=8, kCacheLine=64, kSlotCount=64, kMaxPayload=4096,
           kDataCapacity=1<<20, kMagic=0x57303853, kVersion=1,
           kInvalidHandle=0, kMaxSubscribers=8;
align_up(n,a); compute_layout(page); handle_of_index(idx, slots_offset);
subscriber_lock_path(seg_name, pid, buf, n);
struct Header; struct Slot; enum class SlotState; struct Layout;

// publisher.hpp：单生产者
bool create(const char* name);                  // 创建/重建段并拥有 shm_unlink
bool attach(const char* name);                  // 映射已有段（不拥有 unlink 权）
void set_subscriber_count(std::uint32_t n);     // 设置发布时预置 refs 的初值
std::uint64_t publish(const void* data, std::uint64_t size) noexcept;  // 非阻塞；失败 kInvalidHandle
static int probe_subscriber_lock(const char* seg_name, std::uint32_t pid) noexcept;
std::uint32_t reclaim_dead_subscribers() noexcept;
static bool cleanup_stale(const char* name) noexcept;
Header* header(); void* base(); const Layout& layout();
Slot* slot_at(std::uint64_t idx); Slot* slot_of_handle(std::uint64_t handle);

// subscriber.hpp：延迟初始化 + 模型 A
bool attach(const char* name);                  // 映射 + 五字段校验 + 登记 + flock
bool attach_wait(const char* name, std::uint32_t timeout_ms);
bool take(std::uint64_t handle, const void** out_data, std::uint64_t* out_size) noexcept;
void release(std::uint64_t handle) noexcept;
bool next_handle(std::uint64_t* out_handle) noexcept;
void commit_read() noexcept;
bool attached(); std::uint32_t sub_index();
Header* header(); void* base(); const Layout& layout();
Slot* slot_of_handle(std::uint64_t handle);
namespace w08 { cpu_pause(); now_ms(); }
```

### 13.2 冻结约束与兼容策略

1. **布局冻结**：`kMagic` / `kVersion` / 三区偏移公式 / `Header` / `Slot` 字段顺序与类型冻结；任何字段增删改都必须升 `kVersion` 并走新版段名，不能在 v0.1 段上原位变更。
2. **语义冻结**：句柄即偏移（`kInvalidHandle=0`）；`publish` 不阻塞、满且最旧被引用立即 `kInvalidHandle`；模型 A（发布预置 `refs=subscriber_count` + `take` 不增 `refs` + `release` 减一）；`take` 最多 2 次重试双检；`cleanup_stale` 只清 `magic`/`version` 不匹配的段。
3. **新增不破坏**：允许追加**自由函数或新类**与可选参数的新重载，但不得改上述已有函数签名、不得改 `publish` 的发布点（`publish_seq` release store）。
4. **明确不承诺（v0.1 边界）**：单生产者（多写者需外部互斥或分片）；`kMaxSubscribers <= 8`；单段固定名字（无 RouDi 服务发现）；跨主机网络、序列化、鉴权均不在本库职责内。

### 13.3 发布与复现入口

- `README.md`：快速开始、5 条消息的跨进程示例、API 速查、benchmark 复现命令、已知边界。
- `example.cpp`：单命令 fork 双进程跑通「先订阅后发布 + 零拷贝读取 + 归还」，`RESULT: example_ok=1`。
- `benchmark.cpp` + `run_benchmark.sh`：可重复运行的跨进程端到端延迟原始样本采集（csv），本日只定采集口径，P50/P99/P99.9/最大抖动等统计口径留给 W09-D1 定义，不预设结论。
- `test_report.md`：D5 全部实测数据（8/8 gtest、1800 s 22.93 亿次校验零坏包、ASan/TSan/valgrind 全绿）；之后改动须重跑这三个入口再升级版本。
- 发布动作：确认工作树干净、无二进制被暂存后打 `git tag -a v0.1 -m "W08-D6: zero-copy shm library v0.1"`；tag 指向**完整可运行工程快照**，不是只含改动文件的局部提交（W06-D6 纪律）。