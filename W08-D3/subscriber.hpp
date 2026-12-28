#pragma once
// W08-D3 订阅端 API：延迟初始化、按 handle 零拷贝读、2 次重试双检、读完归还引用
// 引用计数模型 A（与 D2 publisher 一致）：publish 时 refs = subscriber_count（发布即欠账），
// take 不增 refs，每个订阅者读完调 release 做一次 fetch_sub(1)；refs 归零才允许回收。
#include "w08_shm.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>

namespace w08 {
inline void cpu_pause() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}
}  // namespace w08

class Subscriber {
 public:
  Subscriber() = default;
  ~Subscriber() {
    if (base_ != nullptr) ::munmap(base_, L_.total_size);
    if (fd_ >= 0) ::close(fd_);
  }
  Subscriber(const Subscriber&) = delete;
  Subscriber& operator=(const Subscriber&) = delete;

  // 订阅者延迟初始化：构造时不 shm_open、不 mmap；首次 attach/take 时才映射并校验段。
  // 段不存在或 magic/version/布局不符返回 false；「先订阅后发布」的等待轮询留到 D4。
  bool attach(const char* name) {
    if (attached_) return true;
    name_ = name;
    fd_ = ::shm_open(name, O_RDWR, 0600);
    if (fd_ < 0) return false;
    L_ = compute_layout(static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE)));
    base_ = ::mmap(nullptr, L_.total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (base_ == MAP_FAILED) { base_ = nullptr; return false; }
    hdr_ = static_cast<Header*>(base_);
    if (hdr_->magic != kMagic || hdr_->version != kVersion ||
        hdr_->total_size != L_.total_size ||
        hdr_->slots_offset != L_.slots_offset ||
        hdr_->data_offset != L_.data_offset) {
      ::munmap(base_, L_.total_size);
      base_ = nullptr;
      hdr_ = nullptr;
      return false;
    }
    attached_ = true;
    return true;
  }

  // 按 handle 零拷贝映射并读取，最多 2 次重试（每次 acquire 双检，防读取窗口内槽被回收/覆写）。
  // 成功：*out_data 直接指向段内 payload（零拷贝，无中间缓冲）；*out_size = payload_size。
  // 注意：take 不增 refs（refs 已由 publish 预置）；读完必须调用 release(handle)。
  bool take(std::uint64_t handle, const void** out_data,
            std::uint64_t* out_size) noexcept {
    if (!attached_ || out_data == nullptr || out_size == nullptr) return false;
    if (!valid_handle(handle)) return false;
    Slot* s = slot_of_handle(handle);
    for (int attempt = 0; attempt < 2; ++attempt) {
      const std::uint32_t a = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
      if (a != static_cast<std::uint32_t>(SlotState::kPublished)) {
        w08::cpu_pause();
        continue;
      }
      const std::uint64_t seq1 = s->seq;
      const std::uint64_t off  = __atomic_load_n(&s->payload_offset, __ATOMIC_ACQUIRE);
      const std::uint64_t sz   = s->payload_size;
      if (!valid_payload(off, sz)) { w08::cpu_pause(); continue; }
      // 第二次 acquire 读：与第一次比对，确认读取窗口内槽未被回收/覆写
      const std::uint32_t b     = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
      const std::uint64_t off2  = __atomic_load_n(&s->payload_offset, __ATOMIC_ACQUIRE);
      if (a == b && b == static_cast<std::uint32_t>(SlotState::kPublished) &&
          seq1 == s->seq && off == off2) {
        *out_data = static_cast<const char*>(base_) + off;
        *out_size = sz;
        return true;
      }
      w08::cpu_pause();
    }
    return false;
  }

  // 归还引用：__atomic_fetch_sub(1, acq_rel) 与发布者回收前的 acquire 检查构成 release-acquire 链
  void release(std::uint64_t handle) noexcept {
    if (!attached_ || !valid_handle(handle)) return;
    Slot* s = slot_of_handle(handle);
    __atomic_fetch_sub(&s->refs, 1, __ATOMIC_ACQ_REL);
  }

  // 按本地 read_seq 取「下一条」可读消息的句柄，供订阅循环使用（不增 refs）。
  // 若 read_seq 已落后于 reclaim_seq（消息被回收），跳过并推进到 reclaim_seq。
  bool next_handle(std::uint64_t* out_handle) noexcept {
    if (!attached_ || out_handle == nullptr) return false;
    const std::uint64_t pub = __atomic_load_n(&hdr_->publish_seq, __ATOMIC_ACQUIRE);
    const std::uint64_t rec = __atomic_load_n(&hdr_->reclaim_seq, __ATOMIC_ACQUIRE);
    if (read_seq_ < rec) read_seq_ = rec;
    if (read_seq_ >= pub) return false;
    *out_handle = handle_of_index(read_seq_ % kSlotCount, L_.slots_offset);
    return true;
  }
  void commit_read() noexcept { ++read_seq_; }  // 与 release(handle) 配套调用

  bool attached() const noexcept { return attached_; }
  Header* header() const noexcept { return hdr_; }
  void* base() const noexcept { return base_; }
  const Layout& layout() const noexcept { return L_; }
  Slot* slot_of_handle(std::uint64_t handle) const noexcept {
    return reinterpret_cast<Slot*>(static_cast<char*>(base_) + handle);
  }

 private:
  bool valid_handle(std::uint64_t h) const noexcept {
    return h >= L_.slots_offset && h < L_.data_offset &&
           (h - L_.slots_offset) % sizeof(Slot) == 0;
  }
  bool valid_payload(std::uint64_t off, std::uint64_t sz) const noexcept {
    return off >= L_.data_offset &&
           off + align_up(sz, kAlign) <= L_.data_offset + kDataCapacity &&
           (off % kAlign) == 0 &&
           sz >= 1 && sz <= kMaxPayload;
  }

  const char* name_{nullptr};
  int fd_{-1};
  void* base_{nullptr};
  Header* hdr_{nullptr};
  Layout L_{};
  std::uint64_t read_seq_{0};
  bool attached_{false};
};