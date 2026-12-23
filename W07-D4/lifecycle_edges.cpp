// W07-D4 §4.4 成品：两个生命周期边界实验
//   A. 延迟销毁：shm_unlink 只删名字，已映射的父子进程仍可读同一块物理内存
//   B. 后启动（late joiner）：只读最新 vs 保留最近 kKeep 条历史，两种游标策略对照
// 编译：g++ -std=c++17 -O2 -Wall -Wextra lifecycle_edges.cpp -o lifecycle_edges
// 运行：./lifecycle_edges
//   判据：A 打印 name_gone=1 mapped=0xcafebabe inherited=1；
//         B 打印 keep_history=0 first_seen=10 consumed=10 与
//              keep_history=1 first_seen=6 consumed=14；exit=0
#include <fcntl.h>        // O_CREAT, O_EXCL, O_RDWR, O_RDONLY
#include <sched.h>        // sched_yield
#include <sys/mman.h>     // shm_open, shm_unlink, mmap, munmap, MAP_FAILED, MAP_SHARED
#include <sys/wait.h>     // waitpid, WIFEXITED, WEXITSTATUS
#include <unistd.h>       // ftruncate, sysconf, close, fork, _exit

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>  // placement new

namespace {

constexpr const char *kUnlinkName = "/w07d4_edges_unlink";
constexpr const char *kLateName = "/w07d4_edges_late";
constexpr std::size_t kRing = 16;
constexpr std::uint64_t kEarly = 10;  // fork 前已发布的条数（0..9）
constexpr std::uint64_t kTotal = 20;  // 最终发布条数（0..19）
constexpr std::uint64_t kKeep = 4;    // 保留历史策略回看的最近条数

struct Ring {
  alignas(64) std::atomic<std::uint64_t> write_seq{0};
  std::atomic<bool> late_snapshot{false};  // 晚启动者读完 write_seq 后置 true，与父同步
  std::uint64_t data[kRing];
};

[[noreturn]] void die(const char *what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

std::size_t page_size() {
  const long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) die("sysconf(_SC_PAGESIZE)");
  return static_cast<std::size_t>(page);
}

// 实验 A：unlink 只摘名字，已映射内存延迟到所有映射解除才真正释放
int test_unlink_lifetime() {
  const std::size_t pgsz = page_size();
  ::shm_unlink(kUnlinkName);
  const int sfd = ::shm_open(kUnlinkName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (sfd < 0) die("shm_open(A)");
  if (::ftruncate(sfd, static_cast<off_t>(pgsz)) != 0) die("ftruncate(A)");
  void *p = ::mmap(nullptr, pgsz, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
  if (p == MAP_FAILED) die("mmap(A)");
  ::close(sfd);
  std::uint64_t *magic = static_cast<std::uint64_t *>(p);
  *magic = 0xCAFEBABEULL;

  if (::shm_unlink(kUnlinkName) != 0) die("shm_unlink(A)");
  // 名字已删：再按名字打开应失败 ENOENT
  const int probe = ::shm_open(kUnlinkName, O_RDONLY, 0);
  const int gone = (probe < 0 && errno == ENOENT) ? 1 : 0;
  if (probe >= 0) ::close(probe);

  // fork 子进程继承父进程已建立的映射，仍可读到同一块内存
  const pid_t pid = ::fork();
  if (pid < 0) die("fork(A)");
  if (pid == 0) ::_exit(*magic == 0xCAFEBABEULL ? 0 : 1);
  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) die("waitpid(A)");
  const int inherited = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;
  const int ok = (*magic == 0xCAFEBABEULL) ? 1 : 0;

  std::printf("A: name_gone=%d mapped=0x%llx inherited=%d\n", gone,
              static_cast<unsigned long long>(*magic), inherited);
  ::munmap(p, pgsz);
  return (gone && ok && inherited) ? 0 : 1;
}

// 实验 B：晚启动订阅者的两种游标策略
int test_late_joiner(bool keep_history) {
  const std::size_t pgsz = page_size();
  const std::size_t size = ((sizeof(Ring) + pgsz - 1) / pgsz) * pgsz;
  ::shm_unlink(kLateName);
  const int sfd = ::shm_open(kLateName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (sfd < 0) die("shm_open(B)");
  if (::ftruncate(sfd, static_cast<off_t>(size)) != 0) die("ftruncate(B)");
  void *p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
  if (p == MAP_FAILED) die("mmap(B)");
  ::close(sfd);
  Ring *ring = new (p) Ring{};

  // 晚启动前，父已经发布了 0..kEarly-1
  for (std::uint64_t s = 0; s < kEarly; ++s) {
    ring->data[s & (kRing - 1)] = s;
    ring->write_seq.store(s + 1, std::memory_order_release);
  }

  const pid_t pid = ::fork();
  if (pid < 0) die("fork(B)");
  if (pid == 0) {
    // 晚启动者此刻才第一次读到 write_seq（= kEarly），读后置位通知父继续发布；
    // 父在看到 late_snapshot 前不推进 write_seq，故 cur 确定等于 kEarly，不受调度影响
    const std::uint64_t cur = ring->write_seq.load(std::memory_order_acquire);
    const std::uint64_t start =
        keep_history ? (cur > kKeep ? cur - kKeep : 0) : cur;
    ring->late_snapshot.store(true, std::memory_order_release);
    while (ring->write_seq.load(std::memory_order_acquire) < kTotal) ::sched_yield();
    int bad = 0;
    for (std::uint64_t s = start; s < kTotal; ++s) {
      if (ring->data[s & (kRing - 1)] != s) ++bad;
    }
    std::printf("B: keep_history=%d first_seen=%llu consumed=%llu bad=%d\n",
                keep_history ? 1 : 0,
                static_cast<unsigned long long>(start),
                static_cast<unsigned long long>(kTotal - start), bad);
    ::_exit(bad == 0 ? 0 : 1);
  }

  // 等晚启动者快照完 cur 再继续发布，保证它看到的进度确定是 kEarly
  while (!ring->late_snapshot.load(std::memory_order_acquire)) ::sched_yield();
  // 父继续发布 kEarly..kTotal-1
  for (std::uint64_t s = kEarly; s < kTotal; ++s) {
    ring->data[s & (kRing - 1)] = s;
    ring->write_seq.store(s + 1, std::memory_order_release);
  }
  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) die("waitpid(B)");
  const int ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;

  ring->~Ring();
  ::munmap(p, size);
  ::shm_unlink(kLateName);
  return ok;
}

}  // namespace

int main() {
  const int a = test_unlink_lifetime();
  const int b1 = test_late_joiner(false);
  const int b2 = test_late_joiner(true);
  return (a == 0 && b1 == 0 && b2 == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
