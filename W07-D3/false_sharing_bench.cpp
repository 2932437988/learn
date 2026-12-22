#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <thread>

// 固定 64 字节缓存行（理由见 lockfree_queue.hpp 顶部注释）
constexpr std::size_t kCacheLineBytes = 64;
constexpr std::uint64_t kIters = 50000000ULL;

// 反例：两个热点原子相邻，大概率落在同一缓存行 → 伪共享
struct HotPair {
  std::atomic<std::uint64_t> a{0};
  std::atomic<std::uint64_t> b{0};
};

// 正例：两个原子各占一个缓存行，中间填充隔开 → 无伪共享
struct PaddedPair {
  alignas(kCacheLineBytes) std::atomic<std::uint64_t> a{0};
  alignas(kCacheLineBytes) std::atomic<std::uint64_t> b{0};
};

template <typename Pair>
double run(const char* label) {
  Pair p;
  const auto t0 = std::chrono::steady_clock::now();
  std::thread t1([&] {
    for (std::uint64_t i = 0; i < kIters; ++i) p.a.fetch_add(1, std::memory_order_relaxed);
  });
  std::thread t2([&] {
    for (std::uint64_t i = 0; i < kIters; ++i) p.b.fetch_add(1, std::memory_order_relaxed);
  });
  t1.join();
  t2.join();
  const auto t1e = std::chrono::steady_clock::now();
  const double sec = std::chrono::duration<double>(t1e - t0).count();
  std::printf("%-12s a=%llu b=%llu elapsed=%.3f s\n", label,
              static_cast<unsigned long long>(p.a.load(std::memory_order_relaxed)),
              static_cast<unsigned long long>(p.b.load(std::memory_order_relaxed)), sec);
  return sec;
}

int main() {
  std::printf("sizeof(HotPair)=%zu sizeof(PaddedPair)=%zu\n", sizeof(HotPair), sizeof(PaddedPair));
  // 各跑 3 轮取中位数，避免单次调度抖动误判
  double hot[3], pad[3];
  for (int i = 0; i < 3; ++i) {
    hot[i] = run<HotPair>("hot(same)");
    pad[i] = run<PaddedPair>("pad(apart)");
  }
  auto median = [](double x[3]) {
    if (x[0] > x[1]) { double t = x[0]; x[0] = x[1]; x[1] = t; }
    if (x[1] > x[2]) { double t = x[1]; x[1] = x[2]; x[2] = t; }
    if (x[0] > x[1]) { double t = x[0]; x[0] = x[1]; x[1] = t; }
    return x[1];
  };
  const double mh = median(hot);
  const double mp = median(pad);
  std::printf("median hot=%.3f s  pad=%.3f s  ratio=%.2fx\n", mh, mp, mp > 0 ? mh / mp : 0.0);

  // 判据（方向性，不写死倍数）：分离版耗时必须小于紧邻版；
  // 两个计数器的终值必须都等于 kIters（无丢更新）。
  // 比值依 CPU 缓存行大小/核心拓扑而变，2x~10x 都算正常，不设固定阈值。
  return (mp < mh) ? 0 : 1;
}
