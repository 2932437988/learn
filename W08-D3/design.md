# W08 自研零拷贝传输库 · 设计文档（design.md）

> 版本：v0.3-design　·　日期：2026-12-27　·　状态：D1 布局冻结 + D2 发布端 + D3 订阅端实现契约
> 目标：单段共享内存、多进程、零拷贝、变长消息；本周验收「库能在多进程下稳定跑 30 分钟」。
> 设计依据：W07-D1~D6 已跑通的 10 条边界 + iceoryx classic `ChunkHeader` 设计文档（`IOX_C_CHUNK_DEFAULT_USER_PAYLOAD_ALIGNMENT = 8`、段内禁绝对指针、相对偏移 `userPayloadOffset`）。

## 1. 设计目标与非目标

- **目标**：一个进程写、多个进程读；payload 在共享内存里零拷贝直达；支持变长消息；跨进程地址不同仍安全；异常退出可恢复。
- **非目标（本阶段不做）**：跨主机网络传输、序列化格式、服务发现守护进程（D1 用单段 + 固定名字，不做 RouDi）、加密鉴权。
- **故障模型**：读者可能比写者慢（背压）、可能晚启动、可能 `SIGKILL` 崩溃；写者可能先于读者启动。

## 2. 关键不变量（三条，必须全程守住）

1. **段内只有相对偏移，没有绝对指针**：所有跨进程结构体满足 `static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>)` 且不含任何裸指针成员；句柄就是相对段首的字节偏移。**原子字段用裸定长整数承载 + `__atomic_*` 内置函数访问**，不放 `std::atomic` 对象——后者的拷贝构造被删除，会使结构体不满足 `trivially_copyable`（与 iceoryx `ChunkHeader` 全用裸整数一致）。
2. **控制面与数据面分离**：header + slot 数组是控制面（元数据、序号、引用计数）；数据区是数据面（payload），读写 payload 不碰控制面锁。
3. **账本与归还者严格一致**：每个 slot 的 `refs` 等于「当前正在读它的存活订阅者数」，只有 `refs` 归零才允许复用；进程死后由中心账本逐 slot `fetch_sub(1)` 代归还，绝不整槽清零。

## 3. 段布局：header / slot 数组 / 数据区

单段共享内存（`/dev/shm/w08_shm`，自检按场景用不同名字），从段首开始依次三区，**每区起始都是对齐边界**。所有偏移都是相对段首的 `std::uint64_t` 字节数。

```text
偏移 0
┌──────────────────────────────────────────────────────────────┐
│ Region 0 · Header        [0, kSlotsOffset)                   │  magic/version/段大小/三区偏移/序号/首句柄/环形游标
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

// 容量不变量：在途所有 slot 的最大载荷之和 < 数据区容量
static_assert(kSlotCount * kMaxPayload < kDataCapacity,
              "data capacity must exceed max in-flight payload");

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

**不变量**：`0 < kHeaderSize == kSlotsOffset < kDataOffset < kTotalSize`，且三区两两不重叠。父子进程用同一套公式算出的偏移逐字节一致（公式只依赖常量与 `sizeof`，不依赖映射基址）。D2 起集中到 `w08_shm.hpp::compute_layout(page)` 唯一实现；D3 不改布局，`w08_shm.hpp` 与 D2 逐字一致。

### 3.3 Header（控制面全局元数据）

相对 D1 **保留全部原有字段**，D2 仅**新增** `data_write` / `data_read` / `subscriber_count` / `reserved` 四个字段（数据区环形游标与订阅者计数），字段顺序与布局如下：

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
};
static_assert(std::is_trivially_copyable_v<Header> && std::is_standard_layout_v<Header>);
```

- `publish_seq` / `reclaim_seq` 均为裸 `uint64_t`，跨进程原子访存用 `__atomic_*`；`in_flight = publish_seq - reclaim_seq <= kSlotCount` 恒为有界。
- `first_handle` 用 `__atomic_store_n(..., __ATOMIC_RELEASE)` 发布；它只是「最近一条已发布句柄」的便捷入口。D3 订阅端完整句柄通道为 `Subscriber::next_handle()`（本地 `read_seq` 按 `seq % kSlotCount` 推算）与 `first_handle`（最新一条）。
- 新增 `Header` 字段会改变 `sizeof(Header)`，但 `kSlotsOffset = align_up(sizeof(Header), kCacheLine)` 随之自动重算，三区公式仍唯一、父子一致。

### 3.4 Slot 描述符（保持 D1 定义不变）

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
};
static_assert(std::is_trivially_copyable_v<Slot> && std::is_standard_layout_v<Slot>);
```

- `state` / `refs` 为裸整数，`__atomic_store_n(&slot->state, ..., __ATOMIC_RELEASE)` 发布、`__atomic_fetch_sub(&slot->refs, 1, __ATOMIC_ACQ_REL)` 归还。
- 新建段的 slot 数组由 `ftruncate` 得到的全零页初始化（`state = kFree`、`refs = 0`）；异常残留段的校验与清理在 D4 落地。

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
4. 填 `payload_offset / payload_size / alloc_size / seq`，`refs = subscriber_count`，`__atomic_store_n(&slot->state, kPublished, __ATOMIC_RELEASE)`。
5. `data_write = wrap_data(off, alloc_size)`；`__atomic_store_n(&hdr->first_handle, handle, __ATOMIC_RELEASE)`；`__atomic_store_n(&hdr->publish_seq, seq + 1, __ATOMIC_RELEASE)` 作为发布点。返回 `handle`。

**回绕安全性证明**：设 `C = kDataCapacity`，`W = data_write - kDataOffset`，`R = data_read - kDataOffset`。在途字节 `live = (W - R + C) % C <= kSlotCount * kMaxPayload < C`，故空闲 `>= C - 256 KiB = 768 KiB`。触发回绕时 `W` 距 `C` 不足 `alloc_size <= 4096`；由 `live <= 256 KiB` 推得 `R >= W - 256 KiB + C`（或对称情形），总之 `R` 距 `kDataOffset` 至少 `768 KiB`，于是 `[kDataOffset, kDataOffset + alloc_size)` 必落在空闲区 `[W, R)` 内，回绕绝不覆盖存活载荷。这条证明是「改小 `kDataCapacity` 会踩数据」的边界所在。

**内部碎片**：每条形如 `alloc_size - payload_size <= kAlign - 1 = 7` 字节，可量化。

## 6. 把 W07 的三条设计落到本库

| W07 得来的设计 | 本库落点 | 可证伪判据 |
| --- | --- | --- |
| ① 可重定位静态约束（`ZeroCopySend` / `offset_ptr`） | `static_assert(is_trivially_copyable)` + 句柄即偏移、`payload_offset` 即偏移 | `publisher_check` / `subscriber_check` 父子不同基址读回同一 payload |
| ② 控制面/数据面分离 + 引用计数归零回收 | §3 三区布局、`Slot::refs`、`state` release/acquire | `refs == 0` 才回收（D2 背压判据 / D3 `refs_ok` 判据） |
| ③ 中心账本 + 死亡代归还 | §2 不变量 3：谁建段谁持账本；只逐 slot `fetch_sub(1)`，不整槽清零 | 订阅者 `SIGKILL` 后 `flock` 检测、逐槽减一（D4 判据） |

## 7. 为 D2~D6 预留/实现的 API 契约

```cpp
// D2 已实现（publisher.hpp）
Handle publish(const void* data, std::uint64_t size);   // 成功返回句柄；满且被引用/非法参数返回 kInvalidHandle，绝不阻塞
void   simulate_release(Handle h);                      // 仅 D2 自检模拟订阅者归还；D3 由真实 Subscriber::release 取代
// D3 已实现（subscriber.hpp）
bool   attach(const char* name);                        // 订阅者延迟初始化：首次调用才 shm_open + mmap + 校验 magic/version/布局
bool   take(Handle h, const void** out_data, std::uint64_t* out_size);  // 按 handle 零拷贝映射 + 2 次重试双检；不增 refs
void   release(Handle h);                               // __atomic_fetch_sub(&slot->refs, 1, __ATOMIC_ACQ_REL)
bool   next_handle(Handle* out_handle);                 // 按本地 read_seq 取下一条可读句柄（跳过已回收）
void   commit_read();                                   // 与 release 配套，推进本地 read_seq
// D4 待实现
//   attach 轮询等待段就绪（订阅者先于发布者启动）+ flock/heartbeat 崩溃检测与逐槽代归还 + 残留段清理
// D5 测试：gtest 覆盖分配/释放/超时/回收 + 多进程 >=30min + ASan/TSan/valgrind
// D6 冻结 API + README 示例 + benchmark 脚手架 + 提交 v0.1
```

> **契约修订（D3）**：D1/D2 的 API 注释曾写「take 增 refs」，与 D2 `publish()` 把 `refs` 预置为 `subscriber_count` 的实现冲突——若 take 再增 1，则 `refs` 永远归不了零、背压永不释放。D3 统一为**模型 A（发布预置 + 读完归还）**：`publish` 置 `refs = subscriber_count`，`take` **不增** `refs`，每个订阅者读完调一次 `release`（`fetch_sub(1)`）。

## 8. 边界清单（对齐本周验收「多进程稳定跑 30 分钟」）

1. 段布局三区不重叠、偏移公式父子一致（§3）。
2. 句柄是偏移、跨进程不同基址仍正确（§4）。
3. 变长载荷 8 字节对齐、不越界、不重叠（§5）。
4. 订阅者先于发布者启动：`attach` 等待段就绪（D4）。
5. 发布者先于订阅者启动：晚启动游标只读最新或回看历史（D4）。
6. 慢订阅者：`refs` 不归零 → 背压或回收最旧（D2 已实现背压即返回，**不阻塞**）。
7. 订阅者崩溃：`flock` / heartbeat 检测 + 逐槽代归还（D4）。
8. 残留段清理：进程退出前 `shm_unlink`，异常残留按 `magic/version` 校验后清理（D4）。
9. 多订阅者 + 变长载荷长时间压测不泄漏、不踩数据（D5）。
10. 段内结构可重定位，`static_assert` 守住（§2 不变量 1）。

## 9. D2 发布端实现契约（D2 已落地）

- **有界队列**：深度恒为 `kSlotCount`，在途消息 `in_flight = publish_seq - reclaim_seq <= kSlotCount`，内存与延迟上界确定。
- **回收最旧 vs 背压**：队列满时看最旧槽的 `refs`——`refs == 0` 则回收最旧（drop-oldest，写者继续前进）；`refs != 0` 则立即返回 `kInvalidHandle`（背压），**无 sleep、无等锁、无阻塞等待**，由调用方决定丢弃/降频/重试。
- **发布点**：`__atomic_store_n(&hdr->publish_seq, seq + 1, __ATOMIC_RELEASE)` 是唯一的可见性分界；此前所有 payload 字节与 slot 元数据写入对 acquire 读 `publish_seq` 的观察者可见。
- **单生产者假设**：D2 只有一个写进程改 `publish_seq` / `data_write`；多写者需额外互斥或分片（D5/D6 评估，不在本阶段）。

## 10. D3 订阅端实现契约（本日新增）

- **延迟初始化**：`Subscriber` 构造不占 fd、不 mmap；首次 `attach(name)` 才 `shm_open` + `mmap` + 校验 `magic`/`version`/`total_size`/`slots_offset`/`data_offset`，任一不符即 `munmap` 并返回 false。这让「对象先构造、段后就绪」成为可能，也是 D4 等待段就绪的落点。
- **引用计数模型 A（发布预置 + 读完归还）**：`refs` 语义是「尚欠的归还次数」，由 `publish` 置为 `subscriber_count`。`take` 只读不增；调用方消费完 payload 后必须对每个已 take 的 handle 调一次 `release`（`__atomic_fetch_sub(..., __ATOMIC_ACQ_REL)`）。归还时原子减法的 release 侧与发布者回收前 `__atomic_load_n(&refs, __ATOMIC_ACQUIRE)` 配对，构成 happens-before 链，保证归还前对 payload 的读取先于发布者覆写该槽。
- **2 次重试策略（乐观读 + acquire 双检）**：`take` 最多尝试 2 次，每次先 acquire 读 `state == kPublished`，再读 `seq`/`payload_offset`/`payload_size` 并校验偏移落在数据区、8 对齐、`sz ∈ [1, kMaxPayload]`，然后**第二次** acquire 读 `state` 与 `payload_offset`，两次一致才把 `base + off` 作为 `out_data` 返回。若中途槽被回收/覆写（双检不一致）或处于 `kFree`，`cpu_pause()` 后重试，2 次都不通过则返回 false。零拷贝：返回的 `*out_data` 直接指向段内 payload，无中间缓冲。
- **句柄获取通道**：`next_handle(&h)` 用订阅者本地 `read_seq`（从 0 起）计算 `h = handle_of_index(read_seq % kSlotCount, slots_offset)`；先用 acquire 读 `publish_seq` / `reclaim_seq`，若 `read_seq < reclaim_seq` 说明该条已被回收则跳到 `reclaim_seq`，若 `read_seq >= publish_seq` 说明暂无新消息返回 false。消费时 `take(h)` + `release(h)` + `commit_read()` 三步配套。`first_handle` 另提供「取最新一条」的便捷入口。