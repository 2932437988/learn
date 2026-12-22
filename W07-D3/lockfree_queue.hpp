#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

// 固定 64 字节，不用 std::hardware_destructive_interference_size：
// 该常量的值依编译器与目标硬件而变，GCC 明确不推荐在头文件里把它用于 ABI 用途
// （见 GCC bug 116662 与 -Winterference_size）。跨机器交付时固定值更可复现。
constexpr std::size_t kCacheLineBytes = 64;

namespace spsc_detail {
#ifdef RELAXED_BUG
// 反例开关：把同步降级为 relaxed，用于 TSan 对照实验（应报 data race）
constexpr std::memory_order kAcquire = std::memory_order_relaxed;
constexpr std::memory_order kRelease = std::memory_order_relaxed;
#else
// 正例：release 之前对本线程可见的写，对读到该 release 值的 acquire 线程可见
constexpr std::memory_order kAcquire = std::memory_order_acquire;
constexpr std::memory_order kRelease = std::memory_order_release;
#endif
}  // namespace spsc_detail

// SPSC = single producer single consumer：head 只被生产者写，tail 只被消费者写。
// 因此不需要 CAS；两个下标各自只有一个写者，用 acquire/release 配对即可。
template <typename T, std::size_t Capacity>
class SpscRing {
  static_assert(Capacity > 0, "capacity must be positive");
  static_assert((Capacity & (Capacity - 1)) == 0, "capacity must be power of two");
  static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");

 public:
  SpscRing() = default;

  // 生产者调用。满则返回 false，数据未写入。
  bool try_push(const T& v) noexcept {
    const std::size_t t = tail_.load(spsc_detail::kAcquire);  // 读消费者进度
    const std::size_t h = head_.load(std::memory_order_relaxed);  // 本线程独占写
    if (h - t >= Capacity) return false;                      // 无符号差值天然处理回绕
    buffer_[h & (Capacity - 1)] = v;                          // 先写数据
    head_.store(h + 1, spsc_detail::kRelease);                // 再发布进度
    return true;
  }

  // 消费者调用。空则返回 false。
  bool try_pop(T& out) noexcept {
    const std::size_t h = head_.load(spsc_detail::kAcquire);  // 读到 release 值即获得可见性
    const std::size_t t = tail_.load(std::memory_order_relaxed);  // 本线程独占写
    if (h == t) return false;                                 // 空
    out = buffer_[t & (Capacity - 1)];                        // 先读数据
    tail_.store(t + 1, spsc_detail::kRelease);                // 再归还槽位
    return true;
  }

  // 近似长度：两次读之间可能有新写入，只用于观测，不用于正确性判断。
  std::size_t approx_size() const noexcept {
    const std::size_t h = head_.load(spsc_detail::kAcquire);
    const std::size_t t = tail_.load(spsc_detail::kAcquire);
    return h - t;
  }

 private:
  // 两个热点原子各占一个缓存行，避免伪共享：生产者写 head、消费者写 tail，
  // 若落在同一行，每次写都会让对方核心的该行失效，产生不必要的缓存一致性流量。
  alignas(kCacheLineBytes) std::atomic<std::size_t> head_{0};
  alignas(kCacheLineBytes) std::atomic<std::size_t> tail_{0};
  T buffer_[Capacity]{};
};
