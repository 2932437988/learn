#pragma once
// W08-D2 发布端 API：单生产者、有界环形、超容量回收最旧、满且被引用则立即背压（不阻塞）
#include "w08_shm.hpp"

#include <fcntl.h>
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

  // 创建并初始化段（单生产者调用一次）；失败返回 false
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
    __atomic_store_n(&slot->refs, hdr_->subscriber_count, __ATOMIC_RELEASE);
    __atomic_store_n(&slot->state, static_cast<std::uint32_t>(SlotState::kPublished),
                     __ATOMIC_RELEASE);
    hdr_->data_write = wrap_data(off, alloc);
    const std::uint64_t handle = handle_of_index(idx, L_.slots_offset);
    __atomic_store_n(&hdr_->first_handle, handle, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr_->publish_seq, seq + 1, __ATOMIC_RELEASE);  // 发布点
    return handle;
  }

  // 仅供 D2 自检模拟订阅者归还（D3 由真实 Subscriber 调用）
  void simulate_release(std::uint64_t handle) noexcept {
    Slot* s = reinterpret_cast<Slot*>(static_cast<char*>(base_) + handle);
    __atomic_fetch_sub(&s->refs, 1, __ATOMIC_ACQ_REL);
  }

  Header* header() const noexcept { return hdr_; }
  void*   base()   const noexcept { return base_; }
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