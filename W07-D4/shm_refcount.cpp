// W07-D4 §4.2 成品：跨进程 1 生产者 + 2 订阅者，每槽引用计数 + eventfd 唤醒
// 数据面：shm 中的 Slot 数组（每槽 seq + refs + payload）
// 控制面：每个订阅者一个独立 eventfd（避免多个读者抢同一个 eventfd 的计数）
// 编译：g++ -std=c++17 -O2 -Wall -Wextra shm_refcount.cpp -o shm_refcount
// 运行：./shm_refcount
//   判据：打印 reader 0/1 consumed=1000 (sentinel) 与 writer published=1001，exit=0，
//        /dev/shm/w07d4_shm_refcount 无残留
// 反例：把 kSubs 从 2 改成 3（只 fork 2 个读者）→ refs 永远差 1 不归零，生产者背压卡死：
//   timeout 3s ./shm_refcount → exit=124
#include <fcntl.h>        // O_CREAT, O_EXCL, O_RDWR
#include <sched.h>        // sched_yield
#include <sys/eventfd.h>  // eventfd, eventfd_read, eventfd_write, EFD_CLOEXEC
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

constexpr const char *kShmName = "/w07d4_shm_refcount";
constexpr std::size_t kSlots = 8;
constexpr std::uint64_t kTotal = 1000;
constexpr std::uint32_t kSubs = 2;  // 改 3 可复现「引用数永不归零」的反例
constexpr std::uint64_t kSentinel = ~std::uint64_t{0};

struct Slot {
  std::atomic<std::uint64_t> seq{0};   // 0 = 空；否则 = 消息序号 + 1
  std::atomic<std::uint32_t> refs{0};  // 尚未归还该槽的订阅者数
  std::uint64_t payload{0};
};

struct Segment {
  alignas(64) std::atomic<std::uint64_t> write_seq{0};  // 已发布消息总数（含哨兵）
  Slot slots[kSlots];
};

[[noreturn]] void die(const char *what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

}  // namespace

int main() {
  const long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) die("sysconf(_SC_PAGESIZE)");
  const std::size_t pgsz = static_cast<std::size_t>(page);
  // 坑 1：shm 大小按 sizeof(Segment) 向上取整到整页，不能写死一页（见 D3 §4.6）
  const std::size_t size = ((sizeof(Segment) + pgsz - 1) / pgsz) * pgsz;

  ::shm_unlink(kShmName);  // 兜底清理上次崩溃残留；正常退出由末尾 shm_unlink 负责
  const int sfd = ::shm_open(kShmName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (sfd < 0) die("shm_open");
  if (::ftruncate(sfd, static_cast<off_t>(size)) != 0) die("ftruncate");
  void *p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
  if (p == MAP_FAILED) die("mmap");
  ::close(sfd);
  // 坑 2：fork 前 placement-new 构造一次，父子共享同一对象（不能 memset、不能各构造一次）
  Segment *seg = new (p) Segment{};

  // 坑 3：每个订阅者一个独立 eventfd。若共用同一个，默认 eventfd_read 一次清零，
  // 会把「唤醒」从一个读者手里抢走，另一个读者永久阻塞。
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
      // 订阅者 i：等通知 → 把自己进度内的消息全部消费 → 归还引用
      std::uint64_t expect = 0;
      std::uint64_t consumed = 0;
      std::uint64_t counter = 0;
      for (;;) {
        if (::eventfd_read(efd[i], &counter) < 0) die("eventfd_read");
        for (;;) {
          const std::uint64_t published = seg->write_seq.load(std::memory_order_acquire);
          if (expect >= published) break;  // 已追平当前发布进度，回去阻塞等下一次通知
          const std::size_t idx = static_cast<std::size_t>(expect & (kSlots - 1));
          Slot &s = seg->slots[idx];
          // 不变量：生产者先发布槽、再推进 write_seq，且引用计数阻止槽被复用，
          // 所以此处 s.seq 必然等于 expect + 1。
          while (s.seq.load(std::memory_order_acquire) != expect + 1) {
            ::sched_yield();
          }
          const std::uint64_t payload = s.payload;
          // 归还这一份引用；最后一个订阅者把槽标空，允许生产者复用
          const std::uint32_t prev = s.refs.fetch_sub(1, std::memory_order_acq_rel);
          if (prev == 1) s.seq.store(0, std::memory_order_release);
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

  // 生产者：s = 0..kTotal-1 为正常消息，s = kTotal 为哨兵
  for (std::uint64_t s = 0; s <= kTotal; ++s) {
    const std::size_t idx = static_cast<std::size_t>(s & (kSlots - 1));
    Slot &slot = seg->slots[idx];
    // 背压：必须等所有订阅者归还（refs==0）且槽已标空（seq==0）
    while (slot.refs.load(std::memory_order_acquire) != 0 ||
           slot.seq.load(std::memory_order_acquire) != 0) {
      ::sched_yield();
    }
    slot.refs.store(kSubs, std::memory_order_release);
    slot.payload = (s == kTotal) ? kSentinel : s;
    slot.seq.store(s + 1, std::memory_order_release);         // 先发布槽
    seg->write_seq.store(s + 1, std::memory_order_release);   // 再推进全局进度
    for (std::uint32_t i = 0; i < kSubs; ++i) {
      const std::uint64_t one = 1;
      if (::eventfd_write(efd[i], one) < 0) die("eventfd_write");
    }
  }

  for (std::uint32_t i = 0; i < kSubs; ++i) {
    int status = 0;
    if (::waitpid(pids[i], &status, 0) < 0) die("waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      std::fprintf(stderr, "reader %u failed\n", i);
      return EXIT_FAILURE;
    }
  }
  std::printf("writer: published=%llu, all %u readers done\n",
              static_cast<unsigned long long>(kTotal + 1),
              static_cast<unsigned int>(kSubs));

  seg->~Segment();
  ::munmap(p, size);
  for (std::uint32_t i = 0; i < kSubs; ++i) ::close(efd[i]);
  if (::shm_unlink(kShmName) != 0) die("shm_unlink");
  return EXIT_SUCCESS;
}
