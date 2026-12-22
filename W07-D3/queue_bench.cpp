#include "lockfree_queue.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <thread>

using Ring = SpscRing<std::uint64_t, 1024>;

int main(int argc, char** argv) {
  // 默认 200 万条；TSan 下 5~15x 慢，可用命令行参数调小到 200000
  const std::uint64_t total = (argc > 1) ? std::strtoull(argv[1], nullptr, 10) : 2000000ULL;
  Ring ring;
  std::atomic<bool> producer_done{false};
  std::uint64_t push_retries = 0;
  std::uint64_t pop_retries = 0;
  std::uint64_t mismatch = 0;
  std::uint64_t consumed = 0;

  std::thread consumer([&] {
    std::uint64_t expect = 0;
    for (;;) {
      std::uint64_t v = 0;
      if (ring.try_pop(v)) {
        if (v != expect) ++mismatch;
        ++expect;
        ++consumed;
        if (consumed == total) break;
      } else {
        ++pop_retries;
        if (producer_done.load(std::memory_order_acquire) && ring.approx_size() == 0) break;
      }
    }
  });

  const auto t0 = std::chrono::steady_clock::now();
  for (std::uint64_t i = 0; i < total; ++i) {
    while (!ring.try_push(i)) ++push_retries;
  }
  producer_done.store(true, std::memory_order_release);
  consumer.join();
  const auto t1 = std::chrono::steady_clock::now();

  const double sec = std::chrono::duration<double>(t1 - t0).count();
  std::printf("total=%llu consumed=%llu mismatch=%llu push_retries=%llu pop_retries=%llu\n",
              static_cast<unsigned long long>(total),
              static_cast<unsigned long long>(consumed),
              static_cast<unsigned long long>(mismatch),
              static_cast<unsigned long long>(push_retries),
              static_cast<unsigned long long>(pop_retries));
  std::printf("elapsed=%.3f s  throughput=%.2f M msg/s\n", sec,
              sec > 0.0 ? static_cast<double>(total) / sec / 1e6 : 0.0);

  // 判据：consumed == total 且 mismatch == 0（无丢、无乱序、无重复）
  return (consumed == total && mismatch == 0) ? 0 : 1;
}
