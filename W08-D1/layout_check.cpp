// W08-D1 段布局与偏移句柄自检：把 design.md 的三条核心不变量变成可证伪判据
// 判据：layout_ok=1 relocate_ok=1 align_ok=1 varlen_ok=1，exit=0
// 本机 Windows 无 POSIX 头；编译运行在 Ubuntu 22.04：
//   g++ -std=c++17 -O2 -Wall -Wextra layout_check.cpp -o layout_check -lrt
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>

// ---- 与 design.md §3 逐字一致的常量与结构 ----
inline constexpr std::uint64_t kAlign        = 8;
inline constexpr std::uint64_t kCacheLine    = 64;
inline constexpr std::uint64_t kSlotCount    = 64;
inline constexpr std::uint64_t kMaxPayload   = 4096;
inline constexpr std::uint64_t kDataCapacity = 1u << 20;
inline constexpr std::uint32_t kMagic        = 0x57303853;  // "W08S"
inline constexpr std::uint32_t kVersion      = 1;
inline constexpr std::uint64_t kInvalidHandle = 0;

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
  alignas(64) std::uint64_t publish_seq{0};
  alignas(64) std::uint64_t reclaim_seq{0};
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

int main() {
  const std::uint64_t page = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
  const std::uint64_t kHeaderSize    = align_up(sizeof(Header), kCacheLine);
  const std::uint64_t kSlotsOffset   = kHeaderSize;
  const std::uint64_t kSlotArraySize = kSlotCount * sizeof(Slot);
  const std::uint64_t kDataOffset    = align_up(kSlotsOffset + kSlotArraySize, kAlign);
  const std::uint64_t kTotalSize     = align_up(kDataOffset + kDataCapacity, page);

  // 不变量 1：三区对齐、不重叠、总长整页
  const int layout_ok =
      (kSlotsOffset == kHeaderSize) &&
      (kSlotsOffset % kCacheLine == 0) &&
      (kDataOffset >= kSlotsOffset + kSlotArraySize) &&
      (kDataOffset % kAlign == 0) &&
      (kTotalSize >= kDataOffset + kDataCapacity) &&
      (kTotalSize % page == 0) &&
      (kInvalidHandle < kSlotsOffset);

  // 不变量 3：变长消息 8 字节对齐、相邻不重叠、不越界
  int align_ok = 1;
  int varlen_ok = 1;
  std::uint64_t cursor = kDataOffset;
  const std::uint64_t sizes[] = {1, 7, 8, 9, 13, 64, 255, 1023};
  std::uint64_t prev_end = kDataOffset;
  for (std::uint64_t sz : sizes) {
    const std::uint64_t alloc = align_up(sz, kAlign);
    if (alloc % kAlign != 0 || alloc < sz || alloc - sz >= kAlign) align_ok = 0;
    if ((cursor - kDataOffset) % kAlign != 0 || cursor < prev_end) varlen_ok = 0;
    if (cursor + alloc > kDataOffset + kDataCapacity) varlen_ok = 0;
    prev_end = cursor + alloc;
    cursor = prev_end;
  }
  // 每个 payload_size 都在上限内
  for (std::uint64_t sz : sizes) {
    if (sz == 0 || sz > kMaxPayload) varlen_ok = 0;
  }

  // 不变量 2：句柄是偏移，父子不同基址仍解引用出同一逻辑数据
  const char* name = "/w08d1_layout_check";
  ::shm_unlink(name);
  const int fd = ::shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) { std::perror("shm_open"); return 1; }
  if (::ftruncate(fd, static_cast<off_t>(kTotalSize)) != 0) { std::perror("ftruncate"); return 1; }

  void* p = ::mmap(nullptr, kTotalSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { std::perror("mmap"); return 1; }
  auto* hdr = static_cast<Header*>(p);
  new (hdr) Header{};
  hdr->total_size = kTotalSize;
  hdr->slots_offset = kSlotsOffset;
  hdr->data_offset = kDataOffset;

  // 用句柄指向第 0 个 slot：handle = kSlotsOffset + 0 * sizeof(Slot)
  const std::uint64_t handle = kSlotsOffset;
  auto* slot = reinterpret_cast<Slot*>(static_cast<char*>(p) + handle);
  new (slot) Slot{};
  const char msg[] = "W08-D1 zero-copy variable-length payload!";
  const std::uint64_t payload_size = sizeof(msg) - 1;  // 去掉 '\0'
  const std::uint64_t alloc_size = align_up(payload_size, kAlign);
  char* payload = reinterpret_cast<char*>(p) + kDataOffset;
  std::memcpy(payload, msg, payload_size);
  slot->state = static_cast<std::uint32_t>(SlotState::kPublished);
  slot->refs = 1;
  slot->seq = 7;
  slot->payload_offset = kDataOffset;
  slot->payload_size = payload_size;
  slot->alloc_size = alloc_size;
  hdr->first_handle = handle;
  __atomic_store_n(&hdr->publish_seq, 1, __ATOMIC_RELEASE);

  // 子进程映射同一段，基址可能不同（ASLR），只靠 handle 还原
  std::fflush(stdout);
  const pid_t pid = ::fork();
  if (pid < 0) { std::perror("fork"); return 1; }
  if (pid == 0) {
    void* p2 = ::mmap(nullptr, kTotalSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p2 == MAP_FAILED) { std::perror("child mmap"); _exit(2); }
    auto* h2 = static_cast<Header*>(p2);
    const std::uint64_t h = __atomic_load_n(&h2->first_handle, __ATOMIC_ACQUIRE);
    auto* s2 = reinterpret_cast<Slot*>(static_cast<char*>(p2) + h);
    const std::uint64_t off = __atomic_load_n(&s2->payload_offset, __ATOMIC_ACQUIRE);
    const std::uint64_t sz  = __atomic_load_n(&s2->payload_size, __ATOMIC_ACQUIRE);
    const char* data2 = reinterpret_cast<const char*>(p2) + off;
    const int relocate_ok =
        (h2->magic == kMagic && h2->version == kVersion) &&
        (s2->seq == 7 && s2->state == static_cast<std::uint32_t>(SlotState::kPublished)) &&
        (sz == payload_size && std::memcmp(data2, msg, payload_size) == 0) &&
        (h == kSlotsOffset && off == kDataOffset);
    const int base_same = (p2 == p) ? 1 : 0;  // 随 ASLR 浮动，仅观察、不作判据
    std::printf("child: relocate_ok=%d base_same=%d seq=%llu payload_size=%llu\n",
                relocate_ok, base_same,
                static_cast<unsigned long long>(s2->seq),
                static_cast<unsigned long long>(sz));
    std::fflush(stdout);
    ::munmap(p2, kTotalSize);
    _exit(relocate_ok ? 0 : 3);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  const int child_ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;

  std::printf("parent: layout_ok=%d align_ok=%d varlen_ok=%d child_ok=%d total_size=%llu\n",
              layout_ok, align_ok, varlen_ok, child_ok,
              static_cast<unsigned long long>(kTotalSize));
  const int all_ok = layout_ok && align_ok && varlen_ok && child_ok;
  std::printf("RESULT: layout_ok=%d relocate_ok=%d align_ok=%d varlen_ok=%d exit=%d\n",
              layout_ok, child_ok, align_ok, varlen_ok, all_ok ? 0 : 1);

  ::munmap(p, kTotalSize);
  ::close(fd);
  ::shm_unlink(name);
  return all_ok ? 0 : 1;
}