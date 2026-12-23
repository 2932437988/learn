// W07-D4 §4.1 成品：进程内验证「槽位只在引用计数归零后才回收」
// 1 生产者 + 2 消费者（双线程），每槽带 refs 引用计数；消费者 1 故意慢，制造速度不齐。
// 编译：g++ -std=c++17 -O2 -Wall -Wextra -pthread refcount_slot.cpp -o refcount_slot
// 运行：./refcount_slot
//   判据：reclaimed=100000 reuse_waits>0 mismatch=0 且 exit=0
// 反例：g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNO_REFCOUNT refcount_slot.cpp -o refcount_slot_bug
//   timeout 3s ./refcount_slot_bug  → exit=124（生产者覆盖慢订阅者未读的槽，导致其永远等不到自己的消息）
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <thread>

constexpr std::size_t kSlots = 8;        // 2 的幂，用位与代替取模
constexpr std::uint64_t kTotal = 100000;
constexpr std::uint32_t kSubs = 2;       // 订阅者数量 = 每条消息的初始引用数

struct Slot {
  std::atomic<std::uint64_t> seq{0};   // 0 = 空；否则 = 消息序号 + 1（避开 0）
  std::atomic<std::uint32_t> refs{0};  // 尚未归还该槽的订阅者数
  std::uint64_t payload{0};
};

Slot g_slots[kSlots];
std::atomic<std::uint64_t> g_reclaimed{0};      // 最后一个订阅者归还槽位的次数
std::atomic<std::uint64_t> g_reuse_waits{0};    // 生产者因槽未归还而背压等待的次数
std::atomic<std::uint64_t> g_mismatch{0};       // payload 与序号不符的次数

void consumer(std::uint32_t id) {
  std::uint64_t expect = 0;
  const bool slow = (id == 1);  // 消费者 1 故意慢一点
  while (expect < kTotal) {
    const std::size_t idx = static_cast<std::size_t>(expect & (kSlots - 1));
    Slot& s = g_slots[idx];
    // acquire 读到生产者 release 发布的 seq，才获得 payload 的可见性
    while (s.seq.load(std::memory_order_acquire) != expect + 1) {
      std::this_thread::yield();
    }
    if (s.payload != expect) {
      g_mismatch.fetch_add(1, std::memory_order_relaxed);
    }
#ifdef NO_REFCOUNT
    // 反例：第一个读到的消费者就清 seq，生产者随即覆盖，慢消费者再也等不到自己的序号
    s.seq.store(0, std::memory_order_release);
#else
    // 归还自己这一份引用；acq_rel 既发布「我已读完」，也收集其他消费者的读完
    const std::uint32_t prev = s.refs.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1) {
      // 我是最后一个订阅者：槽位此刻才真正可复用
      s.seq.store(0, std::memory_order_release);
      g_reclaimed.fetch_add(1, std::memory_order_relaxed);
    }
#endif
    ++expect;
    if (slow && (expect % 64 == 0)) {
      std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
  }
}

int main() {
  std::thread c0(consumer, 0);
  std::thread c1(consumer, 1);

  for (std::uint64_t s = 0; s < kTotal; ++s) {
    const std::size_t idx = static_cast<std::size_t>(s & (kSlots - 1));
    Slot& slot = g_slots[idx];
#ifndef NO_REFCOUNT
    // 背压：必须等所有订阅者归还（refs==0）且槽已标空（seq==0），才允许复用
    while (slot.refs.load(std::memory_order_acquire) != 0 ||
           slot.seq.load(std::memory_order_acquire) != 0) {
      g_reuse_waits.fetch_add(1, std::memory_order_relaxed);
      std::this_thread::yield();
    }
    slot.refs.store(kSubs, std::memory_order_release);  // 先置引用数
#else
    while (slot.seq.load(std::memory_order_acquire) != 0) {
      g_reuse_waits.fetch_add(1, std::memory_order_relaxed);
      std::this_thread::yield();
    }
#endif
    slot.payload = s;                             // 先写数据
    slot.seq.store(s + 1, std::memory_order_release);  // 再发布进度
  }

  c0.join();
  c1.join();
  std::printf("reclaimed=%llu reuse_waits=%llu mismatch=%llu\n",
              static_cast<unsigned long long>(g_reclaimed.load()),
              static_cast<unsigned long long>(g_reuse_waits.load()),
              static_cast<unsigned long long>(g_mismatch.load()));
#ifdef NO_REFCOUNT
  // 反例：mismatch 或卡死即证明缺少引用计数会让慢订阅者的数据被覆盖
  return (g_mismatch.load() == 0) ? 1 : 0;
#else
  return (g_mismatch.load() == 0 && g_reclaimed.load() == kTotal &&
          g_reuse_waits.load() > 0) ? 0 : 1;
#endif
}
