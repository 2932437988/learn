// W07-D4 §4.3 成品：崩溃边界——flock 存活检测 + 注销未归还引用 + 重启恢复
// 场景：1 生产者（父）+ 1 订阅者（子）。订阅者读到第 kCrashAt 条后 SIGKILL，
//       来不及归还该槽引用；生产者用 flock 非阻塞争锁检测到死亡，强制回收陈旧槽，
//       再 fork 一个新的订阅者从当前进度继续，全程不死锁。
// 编译：g++ -std=c++17 -O2 -Wall -Wextra flock_liveness.cpp -o flock_liveness
// 运行：timeout 10s ./flock_liveness
//   判据：打印 detected subscriber death via flock / cleaned>=1 / restarted subscriber consumed=96，
//         exit=0（无死锁）
#include <fcntl.h>        // O_CREAT, O_EXCL, O_RDWR
#include <sched.h>        // sched_yield
#include <signal.h>       // SIGKILL
#include <sys/file.h>     // flock, LOCK_EX, LOCK_NB, LOCK_UN
#include <sys/mman.h>     // shm_open, shm_unlink, mmap, munmap, MAP_FAILED, MAP_SHARED
#include <sys/wait.h>     // waitpid, WIFSIGNALED, WTERMSIG, WIFEXITED, WEXITSTATUS
#include <unistd.h>       // ftruncate, sysconf, close, fork, _exit, kill, getpid, unlink

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>  // placement new

namespace {

constexpr const char *kShmName = "/w07d4_flock_liveness";
constexpr const char *kLockPath = "/dev/shm/w07d4_alive.lock";
constexpr std::size_t kSlots = 8;
constexpr std::uint64_t kTotal = 100;
constexpr std::uint64_t kCrashAt = 3;  // 旧订阅者读到第 3 条后崩溃
constexpr std::uint64_t kSentinel = ~std::uint64_t{0};

struct Slot {
  std::atomic<std::uint64_t> seq{0};   // 0 = 空；否则 = 消息序号 + 1
  std::atomic<std::uint32_t> refs{0};  // 尚未归还该槽的订阅者数（本例单订阅者，初值 1）
  std::uint64_t payload{0};
};

struct Segment {
  alignas(64) std::atomic<std::uint64_t> write_seq{0};
  std::atomic<bool> sub_ready{false};  // 订阅者拿到 flock 后置 true
  Slot slots[kSlots];
};

Segment *g_seg = nullptr;

[[noreturn]] void die(const char *what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

// 非阻塞争锁判断订阅者是否存活：拿到锁说明原持有者已死，EWOULDBLOCK 说明还活着。
// 关键：父进程从不在 fork 前打开 kLockPath，子进程 fork 后自己 open，
// 两者是独立的 open file description，故 flock 互不干扰（见 man7 flock(2)）。
bool subscriber_alive() {
  const int fd = ::open(kLockPath, O_RDWR);  // 不加 O_CREAT
  if (fd < 0) return false;
  if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
    ::flock(fd, LOCK_UN);
    ::close(fd);
    return false;  // 锁曾空闲 → 原持有者已退出（含 SIGKILL）
  }
  const int err = errno;
  ::close(fd);
  return err == EWOULDBLOCK;  // Linux 上 EWOULDBLOCK == EAGAIN
}

// fork 一个订阅者；start_seq 是它开始消费的第一条序号；crash_at 非 0 表示读到该条后自杀
pid_t spawn_subscriber(std::uint64_t start_seq, bool crash) {
  g_seg->sub_ready.store(false, std::memory_order_release);
  const pid_t pid = ::fork();
  if (pid < 0) die("fork");
  if (pid == 0) {
    // 子进程自己打开并持有 flock 锁；进程退出时内核自动释放
    const int fd = ::open(kLockPath, O_CREAT | O_RDWR, 0666);
    if (fd < 0) die("open(lock)");
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) die("flock(LOCK_EX|LOCK_NB)");
    g_seg->sub_ready.store(true, std::memory_order_release);

    std::uint64_t expect = start_seq;
    std::uint64_t consumed = 0;
    for (;;) {
      if (g_seg->write_seq.load(std::memory_order_acquire) <= expect) {
        ::sched_yield();  // 本例控制面用轮询简化，真实系统用 D2 的 eventfd
        continue;
      }
      const std::size_t idx = static_cast<std::size_t>(expect & (kSlots - 1));
      Slot &s = g_seg->slots[idx];
      while (s.seq.load(std::memory_order_acquire) != expect + 1) ::sched_yield();
      const std::uint64_t payload = s.payload;
      if (crash && expect == kCrashAt) {
        // 模拟崩溃：不归还引用，直接被 SIGKILL 杀死，锁由内核释放
        ::kill(::getpid(), SIGKILL);
        ::_exit(137);  // 不会到达
      }
      const std::uint32_t prev = s.refs.fetch_sub(1, std::memory_order_acq_rel);
      if (prev == 1) s.seq.store(0, std::memory_order_release);
      if (payload == kSentinel) {
        std::printf("restarted subscriber consumed=%llu (sentinel)\n",
                    static_cast<unsigned long long>(consumed));
        ::_exit(EXIT_SUCCESS);
      }
      if (payload != expect) {
        std::fprintf(stderr, "mismatch got=%llu expect=%llu\n",
                     static_cast<unsigned long long>(payload),
                     static_cast<unsigned long long>(expect));
        ::_exit(EXIT_FAILURE);
      }
      ++expect;
      ++consumed;
    }
  }
  while (!g_seg->sub_ready.load(std::memory_order_acquire)) ::sched_yield();
  return pid;
}

}  // namespace

int main() {
  const long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) die("sysconf(_SC_PAGESIZE)");
  const std::size_t pgsz = static_cast<std::size_t>(page);
  const std::size_t size = ((sizeof(Segment) + pgsz - 1) / pgsz) * pgsz;

  ::shm_unlink(kShmName);
  ::unlink(kLockPath);
  const int sfd = ::shm_open(kShmName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (sfd < 0) die("shm_open");
  if (::ftruncate(sfd, static_cast<off_t>(size)) != 0) die("ftruncate");
  void *p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
  if (p == MAP_FAILED) die("mmap");
  ::close(sfd);
  g_seg = new (p) Segment{};

  pid_t cur = spawn_subscriber(0, true);  // 旧订阅者：读到 kCrashAt 后崩溃
  bool death_handled = false;
  std::uint64_t cleaned = 0;

  // 返回 true 表示"本次真的检测到死亡并清理了陈旧槽"，仅作背压循环是否重绑槽的瞬时信号
  auto check_death = [&](std::uint64_t next_seq) -> bool {
    if (death_handled || subscriber_alive()) return false;
    // 检测到死亡：唯一订阅者已死，其未归还的槽不再有人读取，可强制回收
    cleaned = 0;
    for (std::size_t i = 0; i < kSlots; ++i) {
      if (g_seg->slots[i].seq.load(std::memory_order_acquire) != 0) {
        g_seg->slots[i].refs.store(0, std::memory_order_release);
        g_seg->slots[i].seq.store(0, std::memory_order_release);
        ++cleaned;
      }
    }
    std::printf("detected subscriber death via flock, cleaned=%llu stale slots\n",
                static_cast<unsigned long long>(cleaned));
    death_handled = true;
    ::waitpid(cur, nullptr, WNOHANG);          // 非阻塞回收已崩溃的旧订阅者
    cur = spawn_subscriber(next_seq, false);  // 重启：晚启动订阅者从 next_seq 开始
    return true;
  };

  for (std::uint64_t s = 0; s <= kTotal; ++s) {
    // 确定性同步：等旧订阅者读到 kCrashAt 并崩溃，让检测固定发生在 s=kCrashAt+1，
    // 新订阅者固定从 4 开始，consumed 稳定为 kTotal-4=96（带自旋上限防死锁）
    if (s == kCrashAt + 1) {
      int spins = 0;
      while (subscriber_alive() && spins < 20000000) {
        ++spins;
        ::sched_yield();
      }
    }
    check_death(s);
    const std::size_t idx = static_cast<std::size_t>(s & (kSlots - 1));
    while (g_seg->slots[idx].refs.load(std::memory_order_acquire) != 0 ||
           g_seg->slots[idx].seq.load(std::memory_order_acquire) != 0) {
      // 背压时也要检测，否则旧订阅者死在背压上会永久卡住；
      // 只有"本次真的清理了陈旧槽"才跳出重绑，绝不把永久为 true 的 death_handled 当信号
      if (check_death(s)) break;
      ::sched_yield();
    }
    Slot &slot = g_seg->slots[idx];  // Slot 含 atomic 不可赋值，只能重新绑定引用
    slot.refs.store(1, std::memory_order_release);
    slot.payload = (s == kTotal) ? kSentinel : s;
    slot.seq.store(s + 1, std::memory_order_release);
    g_seg->write_seq.store(s + 1, std::memory_order_release);
  }
  check_death(kTotal + 1);

  int status = 0;
  if (::waitpid(cur, &status, 0) < 0) die("waitpid");
  const bool ok = death_handled && cleaned >= 1 &&
                  WIFEXITED(status) && WEXITSTATUS(status) == 0;
  std::printf("writer: published=%llu, survived=%d\n",
              static_cast<unsigned long long>(kTotal + 1), death_handled ? 1 : 0);

  g_seg->~Segment();
  ::munmap(p, size);
  ::shm_unlink(kShmName);
  ::unlink(kLockPath);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
