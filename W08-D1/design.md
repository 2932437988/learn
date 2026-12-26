# W08 自研零拷贝传输库 · 设计文档（design.md）

> 版本：v0.1-design　·　日期：2026-12-25　·　状态：设计冻结（供 W08-D2~D6 实现）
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

单段共享内存（`/dev/shm/w08_shm`），从段首开始依次三区，**每区起始都是对齐边界**。所有偏移都是相对段首的 `std::uint64_t` 字节数。

```text
偏移 0
┌──────────────────────────────────────────────────────────────┐
│ Region 0 · Header        [0, kSlotsOffset)                   │  magic/version/段大小/三区偏移/序号/首句柄
├──────────────────────────────────────────────────────────────┤
│ Region 1 · Slot 数组     [kSlotsOffset, kDataOffset)         │  kSlotCount 个定长 Slot 描述符
├──────────────────────────────────────────────────────────────┤
│ Region 2 · 数据区        [kDataOffset, kTotalSize)           │  变长 payload，按 kAlign=8 对齐切分
└──────────────────────────────────────────────────────────────┘
偏移 kTotalSize（= 页大小整数倍）
```

### 3.1 常量与对齐规则

```cpp
inline constexpr std::uint64_t kAlign        = 8;      // 用户载荷对齐（对齐 iceoryx 默认 8）
inline constexpr std::uint64_t kCacheLine    = 64;     // 隔离易变原子字段，防伪共享
inline constexpr std::uint64_t kSlotCount    = 64;     // slot 描述符个数（环形）
inline constexpr std::uint64_t kMaxPayload   = 4096;   // 单条消息 payload 上限
inline constexpr std::uint64_t kDataCapacity = 1u << 20;  // 数据区 1 MiB
inline constexpr std::uint32_t kMagic        = 0x57303853;  // "W08S"
inline constexpr std::uint32_t kVersion      = 1;
inline constexpr std::uint64_t kInvalidHandle = 0;     // 0 恒不可能是有效 slot 偏移（>= kSlotsOffset > 0）

constexpr std::uint64_t align_up(std::uint64_t n, std::uint64_t a) noexcept {
  return (n + a - 1) / a * a;
}
```

- **对齐规则 R1**：任何 payload 在数据区的起始偏移必须是 `kAlign` 的整数倍。
- **对齐规则 R2**：每条消息占用 `alloc_size = align_up(payload_size, kAlign)` 字节；`payload_size ∈ [1, kMaxPayload]`。
- **对齐规则 R3**：header 与 slot 数组的起点按 `kCacheLine` 对齐；数据区起点按 `kAlign` 对齐；`kTotalSize` 按页大小（`sysconf(_SC_PAGESIZE)`，通常 4096）向上取整，保证 `ftruncate` 长度落整页、无 SIGBUS。
- **对齐理由**：8 字节对齐兼顾跨语言兼容（iceoryx 默认 8，见 `IOX_C_CHUNK_DEFAULT_USER_PAYLOAD_ALIGNMENT`）与 x86-64 访问效率；`align_up` 用整数除法避免位移对非 2 次幂的隐含假设，改 `kAlign` 也安全。

### 3.2 三区偏移计算（唯一公式，禁止各处手写常量）

```cpp
const std::uint64_t kHeaderSize    = align_up(sizeof(Header), kCacheLine);
const std::uint64_t kSlotsOffset   = kHeaderSize;
const std::uint64_t kSlotArraySize = kSlotCount * sizeof(Slot);
const std::uint64_t kDataOffset    = align_up(kSlotsOffset + kSlotArraySize, kAlign);
const std::uint64_t kTotalSize     = align_up(kDataOffset + kDataCapacity, page_size);
```

**不变量**：`0 < kHeaderSize == kSlotsOffset < kDataOffset < kTotalSize`，且三区两两不重叠。父子进程用同一套公式算出的偏移必须逐字节一致（因此公式只依赖常量与 `sizeof`，不依赖映射基址）。

### 3.3 Header（控制面全局元数据）

```cpp
struct alignas(64) Header {
  std::uint32_t magic{kMagic};
  std::uint32_t version{kVersion};
  std::uint64_t total_size{0};       // = kTotalSize
  std::uint64_t slots_offset{0};     // = kSlotsOffset
  std::uint64_t data_offset{0};      // = kDataOffset
  std::uint64_t data_capacity{kDataCapacity};
  std::uint64_t slot_count{kSlotCount};
  std::uint64_t align{kAlign};
  std::uint64_t first_handle{kInvalidHandle};  // 最近一条已发布消息的句柄（演示/自检用）
  alignas(64) std::uint64_t publish_seq{0};  // 已发布序号，独占缓存行；用 __atomic_* 访问
  alignas(64) std::uint64_t reclaim_seq{0};  // 已回收序号，独占缓存行；用 __atomic_* 访问
};
static_assert(std::is_trivially_copyable_v<Header> && std::is_standard_layout_v<Header>);
```

- `magic` + `version`：打开旧段或残留段时先校验，版本不符拒绝接入。
- `publish_seq` / `reclaim_seq` 分置不同缓存行，避免多进程写竞争造成伪共享（W07-D3 教训）；它们是裸 `std::uint64_t`，跨进程原子读写用 `__atomic_load_n(&h->publish_seq, __ATOMIC_ACQUIRE)` / `__atomic_store_n(..., __ATOMIC_RELEASE)`，这样既保证原子性又保持 `trivially_copyable`。
- Header 只放**定长、可平凡拷贝**字段；不放 `std::string`、不放指针、不放 `std::atomic` 对象。

### 3.4 Slot 描述符（控制面每消息元数据）

```cpp
enum class SlotState : std::uint32_t { kFree = 0, kPublished = 1 };

struct Slot {
  std::uint32_t state{static_cast<std::uint32_t>(SlotState::kFree)};  // 用 __atomic_* 访问
  std::uint32_t pad0{0};
  std::uint32_t refs{0};       // 当前持有该 slot 的存活订阅者数；__atomic_fetch_sub(..., __ATOMIC_ACQ_REL)
  std::uint32_t pad1{0};
  std::uint64_t seq{0};                     // 消息全局序号
  std::uint64_t payload_offset{0};          // 相对段首偏移（指向数据区），不是指针
  std::uint64_t payload_size{0};            // 实际载荷字节数
  std::uint64_t alloc_size{0};              // = align_up(payload_size, kAlign)
};
static_assert(std::is_trivially_copyable_v<Slot> && std::is_standard_layout_v<Slot>);
```

- **slot 与 payload 解耦**：slot 数组定长（便于原子索引与回收），payload 在数据区变长。这是 iceoryx「ChunkHeader + 内存池」的简化版。
- `state` / `refs` 是裸整数，`__atomic_store_n(&slot->state, ..., __ATOMIC_RELEASE)` 发布、`__atomic_load_n(&slot->refs, __ATOMIC_ACQUIRE)` 读取、`__atomic_fetch_sub(&slot->refs, 1, __ATOMIC_ACQ_REL)` 归还，原子性不依赖 `std::atomic` 对象。
- `refs` 归零且 `state == kFree` 才可复用；回收按 `seq` 顺序 Progress（D2 展开最旧消息回收策略）。

## 4. 句柄：为什么是偏移量而不是指针

**Handle 定义**：`using Handle = std::uint64_t;`，取值 = 某个 Slot 描述符**相对段首的字节偏移**，即 `kSlotsOffset + index * sizeof(Slot)`。有效句柄恒 `>= kSlotsOffset > 0`，故 `kInvalidHandle = 0` 不会与任何有效槽冲突；这借鉴 Boost.Interprocess `offset_ptr`「用 1 表示空」的思路（本设计有效区从 64 起，故 0 可直接作空）。

**跨进程还原**（任一进程，映射基址为 `base`）：

```cpp
Slot*       slot    = reinterpret_cast<Slot*>(base + handle);           // 由偏移得描述符
const void* payload = reinterpret_cast<const void*>(base + __atomic_load_n(&slot->payload_offset, __ATOMIC_ACQUIRE));  // 零拷贝访问
```

两进程把同一段映射到不同基址 `base_A`、`base_B`：
- 若存绝对指针 `p_A = base_A + off`，在 B 进程解引用 `p_A` 是不可控地址（ASLR 下几乎必 SIGSEGV）；
- 存偏移 `off`，A 用 `base_A + off`、B 用 `base_B + off`，各自落到自己地址空间里的同一逻辑字节 → 零拷贝且安全。

**发布/订阅契约**：
- 发布端写 payload → 写 `slot.payload_offset / payload_size / alloc_size / seq` → `refs` 置订阅者数 → `__atomic_store_n(&slot.state, kPublished, __ATOMIC_RELEASE)` 发布 `handle`。
- 订阅端 acquire 读 `handle` → `base + handle` 得 `Slot*` → `__atomic_load_n(&slot.payload_offset, __ATOMIC_ACQUIRE)` → `base + payload_offset` 只读访问 payload → 读完 `__atomic_fetch_sub(&slot.refs, 1, __ATOMIC_ACQ_REL)`。
- 句柄通过什么通道传给订阅端（eventfd 唤醒 + 一个定长句柄槽，或环形句柄队列）由 D2/D3 定义；D1 只约定「传输的是 offset，不是指针」。

## 5. 变长消息与数据区分配

数据区 `[kDataOffset, kDataOffset + kDataCapacity)` 视作线性字节池（D2 起升级为环形复用）：

1. 请求 `payload_size ∈ [1, kMaxPayload]`，算 `alloc_size = align_up(payload_size, kAlign)`。
2. 在当前写游标 `cursor` 处分配：`slot.payload_offset = cursor`，`cursor += alloc_size`。
3. 若 `cursor + alloc_size > kDataOffset + kDataCapacity`：无可用空间 → 触发最旧消息回收或返回背压（D2 定义策略）。
4. 校验：每个 `payload_offset` 满足 `(payload_offset - kDataOffset) % kAlign == 0`；相邻两条消息区间 `[off, off + alloc_size)` 互不重叠。
5. 数据面读写不拷贝：订阅端直接 `base + payload_offset` 访问，拷贝次数为 0。

**变长与对齐的边界**：`kMaxPayload` 必须小于 `kDataCapacity`，否则单条消息永远放不下；`align_up` 最多引入 `kAlign - 1 = 7` 字节内部碎片，可量化、可接受。

## 6. 把 W07 的三条设计落到本库

| W07 得来的设计 | 本库落点 | 可证伪判据 |
| --- | --- | --- |
| ① 可重定位静态约束（`ZeroCopySend` / `offset_ptr`） | §2 不变量 1：`static_assert(is_trivially_copyable)` + 句柄即偏移、`payload_offset` 即偏移 | `layout_check` 编译期断言 + 父子不同基址读回同一 payload |
| ② 控制面/数据面分离 + 引用计数归零回收 | §3 三区布局、`Slot::refs`、`state` release/acquire | `refs` 归零才可复用（D2/D3 判据） |
| ③ 中心账本 + 死亡代归还 | §2 不变量 3：谁建段谁持账本；只逐 slot `fetch_sub(1)`，不整槽清零 | 订阅者 `SIGKILL` 后 `flock` 检测、逐槽减一（D4 判据） |

## 7. 为 D2~D6 预留的 API 契约（本日只定签名，不实现）

```cpp
// D2 发布端
Handle publish(const void* data, std::uint64_t size);   // 分配 slot+数据区，发布 handle；满时回收最旧或背压
// D3 订阅端
bool   take(Handle h, const void** out_data, std::uint64_t* out_size);  // 按 handle 零拷贝映射并增 refs
void   release(Handle h);                               // refs.fetch_sub(1, acq_rel)
// D4 容错
void   attach();                                        // 订阅者延迟初始化：校验 magic/version 后 mmap
// D5 测试：gtest 覆盖分配/释放/超时/回收 + 多进程 >=30min + ASan/TSan/valgrind
// D6 冻结 API + README 示例 + benchmark 脚手架 + 提交 v0.1
```

## 8. 边界清单（对齐本周验收「多进程稳定跑 30 分钟」）

1. 段布局三区不重叠、偏移公式父子一致（§3）。
2. 句柄是偏移、跨进程不同基址仍正确（§4）。
3. 变长载荷 8 字节对齐、不越界、不重叠（§5）。
4. 订阅者先于发布者启动：`attach` 等待段就绪（D4）。
5. 发布者先于订阅者启动：晚启动游标只读最新或回看历史（D4）。
6. 慢订阅者：`refs` 不归零 → 背压或回收最旧（D2）。
7. 订阅者崩溃：`flock` / heartbeat 检测 + 逐槽代归还（D4）。
8. 残留段清理：进程退出前 `shm_unlink`，异常残留按 `magic/version` 校验后清理（D4）。
9. 多订阅者 + 变长载荷长时间压测不泄漏、不踩数据（D5）。
10. 段内结构可重定位，`static_assert` 守住（§2 不变量 1）。