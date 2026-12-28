#pragma once
// W08-D4 订阅端 API：延迟初始化 + attach_wait 等待段就绪 + 登记/flock 存活锁 + 2 次重试双检 + 读完归还
// 引用计数模型 A（与 D2/D3 publisher 一致）：publish 时 refs = subscriber_count（发布即欠账），
// take 不增 refs 但置位 holders_mask，每个订阅者读完调 release 清位并 fetch_sub(1)；refs 归零才允许回收。
#include "w08_shm.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>

namespace w08 {
inline void cpu_pause() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}
inline std::uint64_t now_ms() noexcept {
  struct timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1000ull + ts.tv_nsec / 1000000ull;
}
}  // namespace w08

class Subscriber {
 public:
  Subscriber() = default;
  ~Subscriber() {
    unregister_self();
    if (base_ != nullptr) ::munmap(base_, L_.total_size);
    if (fd_ >= 0) ::close(fd_);
  }
  Subscriber(const Subscriber&) = delete;
  Subscriber& operator=(const Subscriber&) = delete;

  // 订阅者延迟初始化：构造不 shm_open、不 mmap；首次 attach 才映射、校验、并登记 + 持 flock 锁
  bool attach(const char* name) {
    if (attached_) return true;
    name_ = name;
    fd_ = ::shm_open(name, O_RDWR, 0600);
    if (fd_ < 0) return false;
    L_ = compute_layout(static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE)));
    base_ = ::mmap(nullptr, L_.total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (base_ == MAP_FAILED) { base_ = nullptr; ::close(fd_); fd_ = -1; return false; }
    hdr_ = static_cast<Header*>(base_);
    if (hdr_->magic != kMagic || hdr_->version != kVersion ||
        hdr_->total_size != L_.total_size ||
        hdr_->slots_offset != L_.slots_offset ||
        hdr_->data_offset != L_.data_offset) {
      ::munmap(base_, L_.total_size);
      base_ = nullptr;
      hdr_ = nullptr;
      ::close(fd_);
      fd_ = -1;
      return false;
    }
    if (!register_self()) {  // 登记失败（表满或锁文件失败）→ 回滚映射与 fd
      ::munmap(base_, L_.total_size);
      base_ = nullptr;
      hdr_ = nullptr;
      ::close(fd_);
      fd_ = -1;
      return false;
    }
    attached_ = true;
    return true;
  }

  // D4 新增：订阅者先于发布者启动——轮询等待段就绪，直到 attach 成功或超时
  bool attach_wait(const char* name, std::uint32_t timeout_ms) {
    const std::uint64_t deadline = w08::now_ms() + timeout_ms;
    while (w08::now_ms() < deadline) {
      if (attach(name)) return true;
      struct timespec ts{0, 1000000};  // 1 ms
      ::nanosleep(&ts, nullptr);
    }
    return false;
  }

  // 按 handle 零拷贝映射并读取，最多 2 次重试（每次 acquire 双检，防读取窗口内槽被回收/覆写）。
  // 成功：*out_data 直接指向段内 payload；置位 holders_mask 对应位（不改 refs）。
  // 读完必须调用 release(handle)。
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
      const std::uint32_t b     = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
      const std::uint64_t off2  = __atomic_load_n(&s->payload_offset, __ATOMIC_ACQUIRE);
      if (a == b && b == static_cast<std::uint32_t>(SlotState::kPublished) &&
          seq1 == s->seq && off == off2) {
        __atomic_fetch_or(&s->holders_mask, 1u << sub_index_, __ATOMIC_ACQ_REL);
        *out_data = static_cast<const char*>(base_) + off;
        *out_size = sz;
        return true;
      }
      w08::cpu_pause();
    }
    return false;
  }

  // 归还引用：先清 holders_mask 对应位，再 __atomic_fetch_sub(refs, 1, acq_rel)
  void release(std::uint64_t handle) noexcept {
    if (!attached_ || !valid_handle(handle)) return;
    Slot* s = slot_of_handle(handle);
    const std::uint32_t bit = 1u << sub_index_;
    __atomic_fetch_and(&s->holders_mask, ~bit, __ATOMIC_ACQ_REL);
    __atomic_fetch_sub(&s->refs, 1, __ATOMIC_ACQ_REL);
  }

  // 按本地 read_seq 取「下一条」可读消息的句柄，供订阅循环使用（不增 refs）。
  bool next_handle(std::uint64_t* out_handle) noexcept {
    if (!attached_ || out_handle == nullptr) return false;
    const std::uint64_t pub = __atomic_load_n(&hdr_->publish_seq, __ATOMIC_ACQUIRE);
    const std::uint64_t rec = __atomic_load_n(&hdr_->reclaim_seq, __ATOMIC_ACQUIRE);
    if (read_seq_ < rec) read_seq_ = rec;
    if (read_seq_ >= pub) return false;
    *out_handle = handle_of_index(read_seq_ % kSlotCount, L_.slots_offset);
    return true;
  }
  void commit_read() noexcept { ++read_seq_; }

  bool attached() const noexcept { return attached_; }
  std::uint32_t sub_index() const noexcept { return static_cast<std::uint32_t>(sub_index_); }
  Header* header() const noexcept { return hdr_; }
  void* base() const noexcept { return base_; }
  const Layout& layout() const noexcept { return L_; }
  Slot* slot_of_handle(std::uint64_t handle) const noexcept {
    return reinterpret_cast<Slot*>(static_cast<char*>(base_) + handle);
  }

 private:
  // 在 Header::sub_pids[] CAS 抢占空位，并持 flock 独占锁供发布端探活
  bool register_self() noexcept {
    const std::uint32_t pid = static_cast<std::uint32_t>(::getpid());
    for (std::uint32_t i = 0; i < kMaxSubscribers; ++i) {
      std::uint32_t expected = 0;
      if (__atomic_compare_exchange_n(&hdr_->sub_pids[i], &expected, pid,
                                      false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        sub_index_ = static_cast<int>(i);
        subscriber_lock_path(name_, pid, lock_path_, sizeof(lock_path_));
        lock_fd_ = ::open(lock_path_, O_CREAT | O_RDWR, 0600);
        if (lock_fd_ < 0 || ::flock(lock_fd_, LOCK_EX) != 0) {
          __atomic_store_n(&hdr_->sub_pids[i], 0, __ATOMIC_RELEASE);
          if (lock_fd_ >= 0) ::close(lock_fd_);
          lock_fd_ = -1;
          sub_index_ = -1;
          lock_path_[0] = '\0';
          return false;
        }
        return true;
      }
    }
    return false;  // 登记表满
  }

  // 退登记：清 sub_pids、释放并删除 flock 锁文件
  void unregister_self() noexcept {
    if (sub_index_ >= 0) {
      __atomic_store_n(&hdr_->sub_pids[sub_index_], 0, __ATOMIC_RELEASE);
      sub_index_ = -1;
    }
    if (lock_fd_ >= 0) {
      ::flock(lock_fd_, LOCK_UN);
      ::close(lock_fd_);
      lock_fd_ = -1;
    }
    if (lock_path_[0] != '\0') {
      ::unlink(lock_path_);
      lock_path_[0] = '\0';
    }
  }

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
  int sub_index_{-1};
  int lock_fd_{-1};
  char lock_path_[256]{};
};