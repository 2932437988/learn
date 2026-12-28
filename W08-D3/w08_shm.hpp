#pragma once
// W08-D3 单一真相源：段布局常量、Header/Slot、三区偏移公式，逐字对齐 design.md §3
// 相对 D2 完全不变（D3 不改布局，只在布局之上实现订阅端）
#include <cstdint>
#include <type_traits>

inline constexpr std::uint64_t kAlign         = 8;
inline constexpr std::uint64_t kCacheLine     = 64;
inline constexpr std::uint64_t kSlotCount     = 64;
inline constexpr std::uint64_t kMaxPayload    = 4096;
inline constexpr std::uint64_t kDataCapacity  = 1u << 20;       // 1 MiB
inline constexpr std::uint32_t kMagic         = 0x57303853;     // "W08S"
inline constexpr std::uint32_t kVersion       = 1;
inline constexpr std::uint64_t kInvalidHandle = 0;              // 有效句柄 >= kSlotsOffset > 0

// 设计不变量：数据区容量 > 所有在途 slot 最大载荷之和，
// 故「超容量」由 slot 数组主导，数据区永不比 slot 数组更紧、空满无歧义。
static_assert(kSlotCount * kMaxPayload < kDataCapacity,
              "data capacity must exceed max in-flight payload");

constexpr std::uint64_t align_up(std::uint64_t n, std::uint64_t a) noexcept {
  return (n + a - 1) / a * a;
}

enum class SlotState : std::uint32_t { kFree = 0, kPublished = 1 };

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
  alignas(64) std::uint64_t publish_seq{0};   // 已发布序号（下一条将用 seq）
  alignas(64) std::uint64_t reclaim_seq{0};   // 已回收序号（最旧未回收 seq）
  // D2 新增：数据区 FIFO 环形游标（相对段首字节偏移）与预留订阅者数
  std::uint64_t data_write{0};
  std::uint64_t data_read{0};
  std::uint32_t subscriber_count{0};
  std::uint32_t reserved{0};
};
static_assert(std::is_trivially_copyable_v<Header> && std::is_standard_layout_v<Header>);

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

struct Layout {
  std::uint64_t page{0};
  std::uint64_t header_size{0};
  std::uint64_t slots_offset{0};
  std::uint64_t slot_array_size{0};
  std::uint64_t data_offset{0};
  std::uint64_t total_size{0};
};

inline Layout compute_layout(std::uint64_t page) noexcept {
  Layout L{};
  L.page = page;
  L.header_size = align_up(sizeof(Header), kCacheLine);
  L.slots_offset = L.header_size;
  L.slot_array_size = kSlotCount * sizeof(Slot);
  L.data_offset = align_up(L.slots_offset + L.slot_array_size, kAlign);
  L.total_size = align_up(L.data_offset + kDataCapacity, page);
  return L;
}

inline std::uint64_t handle_of_index(std::uint64_t idx, std::uint64_t slots_offset) noexcept {
  return slots_offset + idx * sizeof(Slot);
}