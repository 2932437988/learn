// W07-D5 §4.3 成品：用 managed_shared_memory 复刻 iceoryx 最核心的 chunk 引用计数回收
// 对照 D4 §4.2 手写版：数据面换成 managed 段内的命名对象 Pool，省掉 shm_open/ftruncate/
//   mmap/向上取整整页/placement-new；控制面仍用每订阅者独立 eventfd（D4 已实测的模式）
// 编译：g++ -std=c++17 -O2 -Wall -Wextra chunk_pool_roudi.cpp -o chunk_pool_roudi -lrt
// 运行：./chunk_pool_roudi
//   判据：reader 0/1 consumed=100 (sentinel)、writer published=101 recycled=101、
//         exit=0；/dev/shm/w07d5_chunk_pool 无残留
// 说明：iceoryx 把"引用计数账本 + 崩溃代归还"集中在 RouDi；本例只做引用计数归零回收，
//       崩溃代归还（used chunk list）在 D6 读源码展开
#include <boost/interprocess/managed_shared_memory.hpp>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sched.h>

using namespace boost::interprocess;

constexpr const char *kName = "w07d5_chunk_pool";
constexpr std::size_t kSlots = 8;
constexpr std::uint64_t kTotal = 100;
constexpr std::uint32_t kSubs = 2;
constexpr std::uint64_t kSentinel = ~std::uint64_t{0};

struct Chunk {
  std::atomic<std::uint64_t> seq{0};   // 0 = 空闲；否则 = 序号 + 1
  std::atomic<std::uint32_t> refs{0};  // 尚未归还该 chunk 的订阅者数
  std::uint64_t payload{0};
};
struct Pool {
  alignas(64) std::atomic<std::uint64_t> write_seq{0};
  Chunk chunks[kSlots];
};

[[noreturn]] void die(const char *what) {
  std::perror(what);
  std::exit(EXIT_FAILURE);
}

int main() {
  shared_memory_object::remove(kName);
  managed_shared_memory seg(create_only, kName, 1 << 16);
  Pool *pool = seg.find_or_construct<Pool>("Pool")();

  int efd[kSubs];
  for (std::uint32_t i = 0; i < kSubs; ++i) {
    efd[i] = ::eventfd(0, EFD_CLOEXEC);
    if (efd[i] < 0) die("eventfd");
  }
  pid_t pids[kSubs];
  for (std::uint32_t i = 0; i < kSubs; ++i) {
    const pid_t pid = ::fork();
    if (pid < 0) die("fork");
    if (pid == 0) {
      std::uint64_t expect = 0, consumed = 0, counter = 0;
      for (;;) {
        if (::eventfd_read(efd[i], &counter) < 0) die("eventfd_read");
        for (;;) {
          const std::uint64_t published =
              pool->write_seq.load(std::memory_order_acquire);
          if (expect >= published) break;
          Chunk &c = pool->chunks[expect & (kSlots - 1)];
          while (c.seq.load(std::memory_order_acquire) != expect + 1) {
            ::sched_yield();
          }
          const std::uint64_t payload = c.payload;
          const std::uint32_t prev = c.refs.fetch_sub(1, std::memory_order_acq_rel);
          if (prev == 1) c.seq.store(0, std::memory_order_release);  // 归零才回收
          if (payload == kSentinel) {
            std::printf("reader %u: consumed=%llu (sentinel)\n", i,
                        static_cast<unsigned long long>(consumed));
            ::_exit(EXIT_SUCCESS);
          }
          if (payload != expect) {
            std::fprintf(stderr, "reader %u: mismatch got=%llu expect=%llu\n", i,
                         static_cast<unsigned long long>(payload),
                         static_cast<unsigned long long>(expect));
            ::_exit(EXIT_FAILURE);
          }
          ++expect;
          ++consumed;
        }
      }
    }
    pids[i] = pid;
  }

  std::uint64_t recycled = 0;
  for (std::uint64_t s = 0; s <= kTotal; ++s) {
    Chunk &c = pool->chunks[s & (kSlots - 1)];
    while (c.refs.load(std::memory_order_acquire) != 0 ||
           c.seq.load(std::memory_order_acquire) != 0) {
      ::sched_yield();
    }
    c.refs.store(kSubs, std::memory_order_release);
    c.payload = (s == kTotal) ? kSentinel : s;
    c.seq.store(s + 1, std::memory_order_release);
    pool->write_seq.store(s + 1, std::memory_order_release);
    ++recycled;
    for (std::uint32_t i = 0; i < kSubs; ++i) {
      const std::uint64_t one = 1;
      if (::eventfd_write(efd[i], one) < 0) die("eventfd_write");
    }
  }
  for (std::uint32_t i = 0; i < kSubs; ++i) {
    int status = 0;
    if (::waitpid(pids[i], &status, 0) < 0) die("waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return EXIT_FAILURE;
  }
  std::printf("writer: published=%llu recycled=%llu\n",
              static_cast<unsigned long long>(kTotal + 1),
              static_cast<unsigned long long>(recycled));
  for (std::uint32_t i = 0; i < kSubs; ++i) ::close(efd[i]);
  shared_memory_object::remove(kName);
  return EXIT_SUCCESS;
}
