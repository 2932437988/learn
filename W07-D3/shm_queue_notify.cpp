// W07-D3 · 4.6 综合练习成品：把 SPSC 环形队列叠到 shm + eventfd 上（fork 模型）
// 编译（Ubuntu 22.04）：
//   g++ -std=c++17 -O2 -Wall -Wextra shm_queue_notify.cpp -o shm_queue_notify
// 运行：./shm_queue_notify
// 反例（证明无通知就一直阻塞、无轮询）：把子进程里两处 eventfd_write 注释掉重编，
//   timeout 3s ./shm_queue_notify  → 退出码 124（父进程永远阻塞在 eventfd_read）
#include "lockfree_queue.hpp"

#include <fcntl.h>        // O_CREAT, O_EXCL, O_RDWR
#include <sys/eventfd.h>  // eventfd, eventfd_read, eventfd_write, EFD_CLOEXEC
#include <sys/mman.h>     // shm_open, shm_unlink, mmap, munmap, MAP_FAILED, MAP_SHARED
#include <sys/wait.h>     // waitpid
#include <unistd.h>       // ftruncate, sysconf, close, fork, _exit

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>            // placement new
#include <type_traits>    // std::is_trivially_copyable

namespace {

constexpr const char *kName = "/shm_queue_notify_demo";
constexpr std::size_t kCap = 1024;             // 与 4.6 框架一致，> kTotal+1
constexpr std::uint64_t kTotal = 1000;
constexpr std::uint64_t kSentinel = ~std::uint64_t{0};  // 结束哨兵

struct Sample {
  std::uint64_t seq;
};
static_assert(std::is_trivially_copyable<Sample>::value, "Sample must be trivially copyable");

using Ring = SpscRing<Sample, kCap>;

[[noreturn]] void die(const char *what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

}  // namespace

int main() {
  const long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) die("sysconf(_SC_PAGESIZE)");
  const std::size_t pgsz = static_cast<std::size_t>(page);
  // 坑 1：大小必须 >= sizeof(Ring)，不能像 D2 写死一页。
  // SpscRing<Sample,1024> 含两个 64 字节对齐原子 + 1024*8 字节 buffer ≈ 8320 字节 > 一页，
  // 写死一页会 mmap 越界、访问时 SIGBUS。向上取整到整页最稳。
  const std::size_t size = ((sizeof(Ring) + pgsz - 1) / pgsz) * pgsz;

  const int sfd = ::shm_open(kName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (sfd < 0) die("shm_open(O_CREAT|O_EXCL) — 上次崩溃残留? rm /dev/shm/shm_queue_notify_demo");
  if (::ftruncate(sfd, static_cast<off_t>(size)) != 0) die("ftruncate");
  void *p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
  if (p == MAP_FAILED) die("mmap");
  ::close(sfd);

  // 坑 2：在 shm 上 placement-new 构造一次 Ring（head_/tail_ 初始化为 0）。
  // 不能 memset 完当 Ring 用，也不能父子各构造一次——fork 前构造好，父子共享同一对象。
  // mmap 返回页对齐地址，天然满足 Ring 内部 alignas(64) 的要求。
  Ring *ring = new (p) Ring{};

  // 坑 3：eventfd 匿名 fd，独立进程拿不到，必须 fork 继承（见 D2 §4.6）。
  const int efd = ::eventfd(0, EFD_CLOEXEC);
  if (efd < 0) die("eventfd");

  const pid_t pid = ::fork();
  if (pid < 0) die("fork");

  if (pid == 0) {
    // 写端（子进程）：先 try_push 成功，再 eventfd_write；顺序反了读端会读到半截数据。
    for (std::uint64_t seq = 0; seq < kTotal; ++seq) {
      while (!ring->try_push(Sample{seq})) {}  // 满则自旋（背压，不丢数据）
      const std::uint64_t one = 1;
      if (::eventfd_write(efd, one) < 0) die("eventfd_write");
    }
    // 结束哨兵走同一条数据面，读端 pop 到它就退出，不必让读端预知 kTotal。
    while (!ring->try_push(Sample{kSentinel})) {}
    const std::uint64_t one = 1;
    if (::eventfd_write(efd, one) < 0) die("eventfd_write");
    std::printf("writer: pushed=%llu\n", static_cast<unsigned long long>(kTotal));
    ::_exit(EXIT_SUCCESS);
  }

  // 读端（父进程）：阻塞等通知 → 醒来把队列 drain 到空 → 全程无轮询。
  std::uint64_t expect = 0;
  bool done = false;
  while (!done) {
    std::uint64_t counter = 0;
    if (::eventfd_read(efd, &counter) < 0) die("eventfd_read");
    Sample s{};
    while (ring->try_pop(s)) {
      if (s.seq == kSentinel) { done = true; break; }
      if (s.seq != expect) {
        std::fprintf(stderr, "seq mismatch: got %llu expect %llu\n",
                     static_cast<unsigned long long>(s.seq),
                     static_cast<unsigned long long>(expect));
        std::exit(EXIT_FAILURE);
      }
      ++expect;
    }
  }

  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) die("waitpid");
  std::printf("reader: popped=%llu, seq 0..%llu contiguous\n",
              static_cast<unsigned long long>(expect),
              static_cast<unsigned long long>(expect - 1));

  ring->~Ring();
  ::munmap(p, size);
  ::close(efd);
  if (::shm_unlink(kName) != 0) die("shm_unlink");
  return (expect == kTotal) ? EXIT_SUCCESS : EXIT_FAILURE;
}
