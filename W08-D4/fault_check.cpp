// W08-D4 容错自检：把打卡表 D4 三条任务变成可证伪判据
// 判据：RESULT: late_join_ok=1 crash_reclaim_ok=1 stale_cleanup_ok=1 multi_sub_ok=1 exit=0
// 编译运行（Ubuntu 22.04）：
//   cd ~/yyx/W08-D4 && g++ -std=c++17 -O2 -Wall -Wextra fault_check.cpp -o fault_check -lrt
#include "publisher.hpp"
#include "subscriber.hpp"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>

static void fill_pattern(char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    p[i] = static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f);
  }
}
static bool check_pattern(const char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    if (p[i] != static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f)) return false;
  }
  return true;
}
static std::uint64_t payload_size_of(std::uint64_t seq) {
  return 1 + (seq * 37) % kMaxPayload;
}
static std::uint32_t registered_count(const Header* h) noexcept {
  std::uint32_t n = 0;
  for (std::uint32_t i = 0; i < kMaxSubscribers; ++i) {
    if (__atomic_load_n(&h->sub_pids[i], __ATOMIC_ACQUIRE) != 0) ++n;
  }
  return n;
}

int main() {
  char buf[kMaxPayload];

  // ---------- 任务①：订阅者先于发布者启动（attach_wait 轮询等待段就绪） ----------
  int late_join_ok = 0;
  {
    const char* name = "/w08d4_late";
    std::fflush(stdout);
    const pid_t pid = ::fork();
    if (pid < 0) { std::perror("fork"); return 1; }
    if (pid == 0) {
      Subscriber sub;  // 先于发布者启动
      if (!sub.attach_wait(name, 3000)) _exit(2);
      // 等发布者把消息发出（最多 3 秒），再 zero-copy 读取并归还
      const std::uint64_t deadline = w08::now_ms() + 3000;
      bool ok = false;
      while (w08::now_ms() < deadline) {
        std::uint64_t h = 0;
        if (sub.next_handle(&h)) {
          const void* data = nullptr;
          std::uint64_t sz = 0;
          if (sub.take(h, &data, &sz) && sz == 777 &&
              check_pattern(static_cast<const char*>(data), sz, 11)) {
            ok = true;
            sub.release(h);
            sub.commit_read();
            break;
          }
        }
        w08::cpu_pause();
      }
      std::printf("child: late_join=%d\n", ok ? 1 : 0);
      std::fflush(stdout);
      _exit(ok ? 0 : 3);
    }
    // 父进程刻意晚 150 ms 才建段，迫使子进程在 attach_wait 里等待
    struct timespec ts{0, 150000000};
    ::nanosleep(&ts, nullptr);
    Publisher pub;
    if (!pub.create(name)) return 1;
    pub.set_subscriber_count(1);
    fill_pattern(buf, 777, 11);
    if (pub.publish(buf, 777) == kInvalidHandle) late_join_ok = 0;
    int status = 0;
    ::waitpid(pid, &status, 0);
    late_join_ok = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;
  }

  // ---------- 任务②(a)：进程崩溃 → flock 探活 + 逐槽代归还（2 订阅者对照） ----------
  int crash_reclaim_ok = 0;
  {
    Publisher pub;
    if (!pub.create("/w08d4_crash")) return 1;
    pub.set_subscriber_count(2);  // A、B 两个订阅者各欠一笔
    const std::uint64_t kMsgs = 8;

    // 订阅者 A：正常 take + release 全部 8 条，随后自旋持锁保持存活
    std::fflush(stdout);
    const pid_t pidA = ::fork();
    if (pidA < 0) { std::perror("fork A"); return 1; }
    if (pidA == 0) {
      Subscriber sub;
      if (!sub.attach("/w08d4_crash")) _exit(2);
      const std::uint64_t deadline = w08::now_ms() + 5000;
      std::uint64_t done = 0;
      while (done < kMsgs && w08::now_ms() < deadline) {
        std::uint64_t h = 0;
        if (sub.next_handle(&h)) {
          const void* data = nullptr;
          std::uint64_t sz = 0;
          if (sub.take(h, &data, &sz)) {
            sub.release(h);
            sub.commit_read();
            ++done;
          }
        } else {
          w08::cpu_pause();
        }
      }
      if (done != kMsgs) _exit(3);
      for (;;) { struct timespec s{0, 1000000}; ::nanosleep(&s, nullptr); }  // 保持存活锁
    }

    // 订阅者 B：take 全部 8 条但不 release，随即 SIGKILL 崩溃（不跑析构，锁由内核释放）
    std::fflush(stdout);
    const pid_t pidB = ::fork();
    if (pidB < 0) { std::perror("fork B"); return 1; }
    if (pidB == 0) {
      Subscriber sub;
      if (!sub.attach("/w08d4_crash")) _exit(2);
      const std::uint64_t deadline = w08::now_ms() + 5000;
      std::uint64_t done = 0;
      while (done < kMsgs && w08::now_ms() < deadline) {
        std::uint64_t h = 0;
        if (sub.next_handle(&h)) {
          const void* data = nullptr;
          std::uint64_t sz = 0;
          if (sub.take(h, &data, &sz)) {
            sub.commit_read();  // 故意不 release
            ++done;
          }
        } else {
          w08::cpu_pause();
        }
      }
      if (done != kMsgs) _exit(3);
      ::kill(::getpid(), SIGKILL);
      _exit(99);
    }

    // 等 A、B 都登记完成，再发布 kMsgs 条
    const std::uint64_t reg_deadline = w08::now_ms() + 3000;
    while (registered_count(pub.header()) < 2 && w08::now_ms() < reg_deadline) {
      w08::cpu_pause();
    }
    for (std::uint64_t seq = 0; seq < kMsgs; ++seq) {
      fill_pattern(buf, payload_size_of(seq), seq);
      if (pub.publish(buf, payload_size_of(seq)) == kInvalidHandle) return 1;
    }
    int stB = 0;
    ::waitpid(pidB, &stB, 0);
    const bool b_killed = WIFSIGNALED(stB) && WTERMSIG(stB) == SIGKILL;

    // 中心账本代归还：只应回收 B，A 仍存活
    const std::uint32_t reclaimed = pub.reclaim_dead_subscribers();
    bool refs_zero = true;
    bool mask_zero = true;
    for (std::uint64_t idx = 0; idx < kMsgs; ++idx) {
      Slot* s = pub.slot_at(idx);
      if (__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE) != 0) refs_zero = false;
      if (__atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE) != 0) mask_zero = false;
    }
    const bool a_alive = registered_count(pub.header()) == 1;

    // 清理仍在自旋的 A（此时 A 已无未归还引用，代归还只清登记不减 refs）
    ::kill(pidA, SIGKILL);
    int stA = 0;
    ::waitpid(pidA, &stA, 0);
    pub.reclaim_dead_subscribers();

    crash_reclaim_ok = (b_killed && reclaimed == 1 && refs_zero && mask_zero && a_alive) ? 1 : 0;
    std::printf("crash: b_killed=%d reclaimed=%u refs_zero=%d mask_zero=%d a_alive=%d\n",
                b_killed ? 1 : 0, reclaimed, refs_zero ? 1 : 0,
                mask_zero ? 1 : 0, a_alive ? 1 : 0);
  }

  // ---------- 任务②(b)：异常残留段清理（magic/version 校验后 unlink） ----------
  int stale_cleanup_ok = 1;
  {
    const char* bad = "/w08d4_stale";
    // 裸 shm_open 造一个坏 magic 的残留段（模拟进程 SIGKILL 没跑析构）
    int fd = ::shm_open(bad, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) { std::perror("shm_open stale"); return 1; }
    if (::ftruncate(fd, 4096) != 0) { std::perror("ftruncate stale"); return 1; }
    void* p = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { std::perror("mmap stale"); return 1; }
    Header* h = static_cast<Header*>(p);
    h->magic = 0xdeadbeef;
    h->version = 99;
    ::munmap(p, 4096);
    ::close(fd);

    const bool cleaned = Publisher::cleanup_stale(bad);
    int probe = ::shm_open(bad, O_RDWR, 0600);
    if (probe >= 0) ::close(probe);
    if (!cleaned || probe >= 0) stale_cleanup_ok = 0;

    // 合法段不得被 cleanup_stale 误删
    const char* legit = "/w08d4_stale_ok";
    Publisher ok;
    if (!ok.create(legit)) return 1;
    const bool wrongly_cleaned = Publisher::cleanup_stale(legit);
    int probe2 = ::shm_open(legit, O_RDWR, 0600);
    if (probe2 >= 0) ::close(probe2);
    if (wrongly_cleaned || probe2 < 0) stale_cleanup_ok = 0;
    std::printf("stale: cleaned=%d gone=%d legit_kept=%d\n",
                cleaned ? 1 : 0, probe < 0 ? 1 : 0, probe2 >= 0 ? 1 : 0);
  }

  // ---------- 任务③：多订阅者 + 变长载荷压测 ----------
  int multi_sub_ok = 1;
  {
    const char* name = "/w08d4_multi";
    const std::uint64_t kMsgs = 40;  // <= kSlotCount，不发生回收，3 个订阅者各读全 40 条
    Publisher pub;
    if (!pub.create(name)) return 1;
    pub.set_subscriber_count(3);

    // 必须循环 fork、子进程立刻 _exit；绝不能写 {::fork(), ::fork(), ::fork()}：
    // fork 返回后子进程会继续求值同一初始化列表里剩余的 fork()，派生出孙子进程，
    // 订阅者数失控 → refs 被多减下溢。任务①②是单条 fork 故不受影响。
    pid_t pids[3] = {-1, -1, -1};
    for (int k = 0; k < 3; ++k) {
      const pid_t pid = ::fork();
      if (pid < 0) { std::perror("fork multi"); return 1; }
      if (pid == 0) {
        Subscriber sub;
        if (!sub.attach(name)) _exit(2);
        const std::uint64_t deadline = w08::now_ms() + 5000;
        std::uint64_t done = 0;
        while (done < kMsgs && w08::now_ms() < deadline) {
          std::uint64_t h = 0;
          if (sub.next_handle(&h)) {
            const void* data = nullptr;
            std::uint64_t sz = 0;
            if (sub.take(h, &data, &sz) &&
                sz == payload_size_of(done) &&
                check_pattern(static_cast<const char*>(data), sz, done)) {
              sub.release(h);
              sub.commit_read();
              ++done;
            }
          } else {
            w08::cpu_pause();
          }
        }
        _exit(done == kMsgs ? 0 : 3);
      }
      pids[k] = pid;
    }

    // 等 3 个订阅者全部登记完成，再发布变长消息
    const std::uint64_t reg_deadline = w08::now_ms() + 3000;
    while (registered_count(pub.header()) < 3 && w08::now_ms() < reg_deadline) {
      w08::cpu_pause();
    }
    int pub_ok = 1;
    for (std::uint64_t seq = 0; seq < kMsgs; ++seq) {
      const std::uint64_t sz = payload_size_of(seq);
      fill_pattern(buf, sz, seq);
      if (pub.publish(buf, sz) == kInvalidHandle) pub_ok = 0;
    }
    int child_ok = 1;
    for (int k = 0; k < 3; ++k) {
      int st = 0;
      ::waitpid(pids[k], &st, 0);
      if (!(WIFEXITED(st) && WEXITSTATUS(st) == 0)) child_ok = 0;
    }
    int refs_zero = 1;
    for (std::uint64_t idx = 0; idx < kMsgs; ++idx) {
      Slot* s = pub.slot_at(idx);
      if (__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE) != 0 ||
          __atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE) != 0) {
        refs_zero = 0;
      }
    }
    multi_sub_ok = pub_ok && child_ok && refs_zero;
    std::printf("multi: pub_ok=%d child_ok=%d refs_zero=%d msgs=%llu\n",
                pub_ok, child_ok, refs_zero,
                static_cast<unsigned long long>(kMsgs));
  }

  const int all_ok = late_join_ok && crash_reclaim_ok && stale_cleanup_ok && multi_sub_ok;
  std::printf("RESULT: late_join_ok=%d crash_reclaim_ok=%d stale_cleanup_ok=%d multi_sub_ok=%d exit=%d\n",
              late_join_ok, crash_reclaim_ok, stale_cleanup_ok, multi_sub_ok, all_ok ? 0 : 1);
  return all_ok ? 0 : 1;
}
