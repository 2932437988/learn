#pragma once
// W08-D4 发布端 API：在 D3 基础上增加崩溃代归还（flock 探活 + 逐槽 holders_mask 代归还）与残留段清理
#include "w08_shm.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <new>

class Publisher {
 public:
  Publisher() = default;
  ~Publisher() {
    if (base_ != nullptr) ::munmap(base_, L_.total_size);
    if (fd_ >= 0) ::close(fd_);
    if (created_ && name_ != nullptr) ::shm_unlink(name_);
  }
  Publisher(const Publisher&) = delete;
  Publisher& operator=(const Publisher&) = delete;

  // 创建并初始化段（单生产者调用一次）；已存在的同名残留段会被先 unlink 重建
  bool create(const char* name) {
    name_ = name;
    created_ = true;
    ::shm_unlink(name);
    fd_ = ::shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd_ < 0) { std::perror("shm_open"); return false; }
    L_ = compute_layout(static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE)));
    if (::ftruncate(fd_, static_cast<off_t>(L_.total_size)) != 0) {
      std::perror("ftruncate"); return false;
    }
    base_ = ::mmap(nullptr, L_.total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (base_ == MAP_FAILED) { std::perror("mmap"); base_ = nullptr; return false; }
    hdr_ = static_cast<Header*>(base_);
    new (hdr_) Header{};
    hdr_->total_size = L_.total_size;
    hdr_->slots_offset = L_.slots_offset;
    hdr_->data_offset = L_.data_offset;
    hdr_->data_write = L_.data_offset;
    hdr_->data_read = L_.data_offset;
    return true;
  }

  // 映射已有段（订阅端/子进程用；不初始化、不拥有 shm_unlink 权）
  bool attach(const char* name) {
    name_ = name;
    created_ = false;
    fd_ = ::shm_open(name, O_RDWR, 0600);
    if (fd_ < 0) { std::perror("shm_open attach"); return false; }
    L_ = compute_layout(static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE)));
    base_ = ::mmap(nullptr, L_.total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (base_ == MAP_FAILED) { std::perror("mmap attach"); base_ = nullptr; return false; }
    hdr_ = static_cast<Header*>(base_);
    if (hdr_->magic != kMagic || hdr_->version != kVersion) return false;
    return true;
  }

  void set_subscriber_count(std::uint32_t n) noexcept { hdr_->subscriber_count = n; }

  // design.md §7 API：合法返回句柄，满且最旧被引用或参数非法立即返回 kInvalidHandle（绝不阻塞）
  std::uint64_t publish(const void* data, std::uint64_t size) noexcept {
    if (data == nullptr || size == 0 || size > kMaxPayload) return kInvalidHandle;
    const std::uint64_t alloc = align_up(size, kAlign);
    const std::uint64_t seq = __atomic_load_n(&hdr_->publish_seq, __ATOMIC_RELAXED);
    const std::uint64_t idx = seq % kSlotCount;
    Slot* slot = slot_at(idx);

    // 有界队列：该槽仍被占用（in-flight == kSlotCount）时，先看能否回收最旧
    if (__atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) ==
        static_cast<std::uint32_t>(SlotState::kPublished)) {
      // 账本与归还者一致：refs != 0 说明有存活订阅者未归还 → 立即背压，不等待
      if (__atomic_load_n(&slot->refs, __ATOMIC_ACQUIRE) != 0) return kInvalidHandle;
      // 回收最旧：按 FIFO 同步推进数据区读游标，释放该槽
      hdr_->data_read = wrap_data(hdr_->data_read, slot->alloc_size);
      __atomic_store_n(&slot->state, static_cast<std::uint32_t>(SlotState::kFree),
                       __ATOMIC_RELEASE);
      hdr_->reclaim_seq = seq - kSlotCount + 1;
    }

    // 数据区尾部放不下则回绕到数据区起点（不变式保证回绕区必空闲，见教程 §3.3 证明）
    if (hdr_->data_write + alloc > L_.data_offset + kDataCapacity) {
      hdr_->data_write = L_.data_offset;
    }
    const std::uint64_t off = hdr_->data_write;
    std::memcpy(static_cast<char*>(base_) + off, data, size);

    slot->payload_offset = off;
    slot->payload_size = size;
    slot->alloc_size = alloc;
    slot->seq = seq;
    __atomic_store_n(&slot->holders_mask, 0, __ATOMIC_RELEASE);  // D4：新发布槽无持有者
    __atomic_store_n(&slot->refs, hdr_->subscriber_count, __ATOMIC_RELEASE);
    __atomic_store_n(&slot->state, static_cast<std::uint32_t>(SlotState::kPublished),
                     __ATOMIC_RELEASE);
    hdr_->data_write = wrap_data(off, alloc);
    const std::uint64_t handle = handle_of_index(idx, L_.slots_offset);
    __atomic_store_n(&hdr_->first_handle, handle, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr_->publish_seq, seq + 1, __ATOMIC_RELEASE);  // 发布点
    return handle;
  }

  // D4 新增：flock 探活——锁已被释放（或无锁文件）返回 1=已死；仍被持有返回 0=存活
  static int probe_subscriber_lock(const char* seg_name, std::uint32_t pid) noexcept {
    char path[256];
    subscriber_lock_path(seg_name, pid, path, sizeof(path));
    const int fd = ::open(path, O_RDONLY);
    if (fd < 0) return 1;  // 无锁文件：订阅者已退出或已清理
    const int r = ::flock(fd, LOCK_EX | LOCK_NB);
    ::close(fd);
    return r == 0 ? 1 : 0;  // 抢到锁 = 持有者已死；EWOULDBLOCK = 仍存活
  }

  // D4 新增：中心账本崩溃代归还。逐槽按 holders_mask 代归还，绝不整槽清零（W07-D4 纪律）
  // 返回代归还的订阅者个数；调用方需在发布者进程持有段时调用
  std::uint32_t reclaim_dead_subscribers() noexcept {
    std::uint32_t reclaimed = 0;
    for (std::uint32_t i = 0; i < kMaxSubscribers; ++i) {
      const std::uint32_t pid = __atomic_load_n(&hdr_->sub_pids[i], __ATOMIC_ACQUIRE);
      if (pid == 0) continue;
      if (probe_subscriber_lock(name_, pid) == 0) continue;  // 锁仍被持有 = 存活
      const std::uint32_t bit = 1u << i;
      for (std::uint64_t idx = 0; idx < kSlotCount; ++idx) {
        Slot* s = slot_at(idx);
        const std::uint32_t mask = __atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE);
        if ((mask & bit) != 0u) {
          __atomic_fetch_sub(&s->refs, 1, __ATOMIC_ACQ_REL);  // 只归还该订阅者欠的那一笔
          __atomic_fetch_and(&s->holders_mask, ~bit, __ATOMIC_ACQ_REL);
        }
      }
      __atomic_store_n(&hdr_->sub_pids[i], 0, __ATOMIC_RELEASE);
      char path[256];
      subscriber_lock_path(name_, pid, path, sizeof(path));
      ::unlink(path);
      ++reclaimed;
    }
    return reclaimed;
  }

  // D4 新增：残留段清理——按 magic/version 校验，损坏/异版本段则 shm_unlink；合法段不动
  // 返回 true 表示清理了一个残留段，false 表示无残留或段合法
  static bool cleanup_stale(const char* name) noexcept {
    const int fd = ::shm_open(name, O_RDWR, 0600);
    if (fd < 0) return false;
    const std::uint64_t page = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    void* p = ::mmap(nullptr, page, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { ::close(fd); return false; }
    const Header* h = static_cast<const Header*>(p);
    const bool stale = (h->magic != kMagic || h->version != kVersion);
    ::munmap(p, page);
    ::close(fd);
    if (stale) ::shm_unlink(name);
    return stale;
  }

  Header* header() const noexcept { return hdr_; }
  void* base() const noexcept { return base_; }
  const Layout& layout() const noexcept { return L_; }
  Slot* slot_at(std::uint64_t idx) const noexcept {
    return reinterpret_cast<Slot*>(static_cast<char*>(base_) +
                                   L_.slots_offset + idx * sizeof(Slot));
  }
  Slot* slot_of_handle(std::uint64_t handle) const noexcept {
    return reinterpret_cast<Slot*>(static_cast<char*>(base_) + handle);
  }

 private:
  std::uint64_t wrap_data(std::uint64_t off, std::uint64_t delta) const noexcept {
    return L_.data_offset + (off - L_.data_offset + delta) % kDataCapacity;
  }

  const char* name_{nullptr};
  int fd_{-1};
  void* base_{nullptr};
  Header* hdr_{nullptr};
  Layout L_{};
  bool created_{false};
};