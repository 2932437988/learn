// W08-D5 多进程长时间压测：对齐打卡表 D5 任务②「不少于 30 分钟」
// 单生产者 + N 订阅者，变长载荷，按 seq 生成/校验 pattern，全程统计发布/消费/背压/校验失败。
// 编译运行（Ubuntu 22.04）：
//   cd ~/yyx/W08-D5 && g++ -std=c++17 -O2 -Wall -Wextra stress_check.cpp -o stress_check -lrt
//   ./stress_check --seconds=1800 --subs=2     # 正式验收（30 分钟）
//   ./stress_check --seconds=10 --subs=2       # 冒烟（先验证逻辑）
#include "publisher.hpp"
#include "subscriber.hpp"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
volatile sig_atomic_t g_stop = 0;
void on_stop(int) { g_stop = 1; }

void fill_pattern(char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    p[i] = static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f);
  }
}
bool check_pattern(const char* p, std::uint64_t n, std::uint64_t tag) {
  for (std::uint64_t i = 0; i < n; ++i) {
    if (p[i] != static_cast<char>((tag * 131 + i * 17 + 7) & 0x7f)) return false;
  }
  return true;
}
std::uint64_t payload_size_of(std::uint64_t seq) { return 1 + (seq * 37) % kMaxPayload; }

struct SubReport {
  std::uint64_t consumed{0};
  std::uint64_t bad{0};
};
}  // namespace

int main(int argc, char** argv) {
  std::uint64_t seconds = 1800;  // 默认 30 分钟
  int subs = 2;
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--seconds=", 10) == 0) {
      seconds = std::strtoull(argv[i] + 10, nullptr, 10);
    } else if (std::strncmp(argv[i], "--subs=", 7) == 0) {
      subs = static_cast<int>(std::strtol(argv[i] + 7, nullptr, 10));
    }
  }
  if (seconds == 0 || subs < 1 || subs > static_cast<int>(kMaxSubscribers)) {
    std::fprintf(stderr, "usage: %s [--seconds=N] [--subs=1..%u]\n",
                 argv[0], kMaxSubscribers);
    return 2;
  }

  const char* name = "/w08d5_stress";
  Publisher pub;
  if (!pub.create(name)) return 1;
  pub.set_subscriber_count(static_cast<std::uint32_t>(subs));

  // 每个订阅者一个回报管道（fork 前建，子进程写回统计，父进程汇总）
  int report_fd[8][2];
  pid_t pids[8];
  for (int k = 0; k < subs; ++k) {
    if (::pipe(report_fd[k]) != 0) { std::perror("pipe"); return 1; }
    const pid_t pid = ::fork();
    if (pid < 0) { std::perror("fork"); return 1; }
    if (pid == 0) {
      ::close(report_fd[k][0]);
      ::signal(SIGTERM, on_stop);
      {
        Subscriber sub;
        if (!sub.attach(name)) _exit(2);
        SubReport rep{};
        while (!g_stop) {
          std::uint64_t h = 0;
          if (sub.next_handle(&h)) {
            const void* data = nullptr;
            std::uint64_t sz = 0;
            if (sub.take(h, &data, &sz)) {
              const std::uint64_t seq = sub.slot_of_handle(h)->seq;
              if (sz == payload_size_of(seq) &&
                  check_pattern(static_cast<const char*>(data), sz, seq)) {
                ++rep.consumed;
              } else {
                ++rep.bad;
              }
              sub.release(h);
              sub.commit_read();
            }
          } else {
            w08::cpu_pause();
          }
        }
        // 离开作用域：~Subscriber 退登记、释放 flock 锁文件、munmap
        if (::write(report_fd[k][1], &rep, sizeof(rep)) != sizeof(rep)) _exit(4);
      }
      ::close(report_fd[k][1]);
      _exit(0);
    }
    ::close(report_fd[k][1]);
    pids[k] = pid;
  }

  // 等全部订阅者登记完成
  const std::uint64_t reg_deadline = w08::now_ms() + 3000;
  auto registered_count = [&]() {
    std::uint32_t n = 0;
    for (std::uint32_t i = 0; i < kMaxSubscribers; ++i) {
      if (__atomic_load_n(&pub.header()->sub_pids[i], __ATOMIC_ACQUIRE) != 0) ++n;
    }
    return n;
  };
  while (registered_count() < static_cast<std::uint32_t>(subs) &&
         w08::now_ms() < reg_deadline) {
    w08::cpu_pause();
  }

  char buf[kMaxPayload];
  std::uint64_t published = 0;
  std::uint64_t backpressure = 0;
  const std::uint64_t t0 = w08::now_ms();
  const std::uint64_t deadline = t0 + seconds * 1000ull;
  while (w08::now_ms() < deadline) {
    const std::uint64_t sz = payload_size_of(published);
    fill_pattern(buf, sz, published);
    if (pub.publish(buf, sz) != kInvalidHandle) {
      ++published;
    } else {
      ++backpressure;  // 有界队列满且最旧被引用：非阻塞背压
    }
  }
  const std::uint64_t elapsed_s = (w08::now_ms() - t0) / 1000ull;

  // 先排空在途消息：模型 A 下 publish 预置 refs=subscriber_count，
  // 必须等所有已发布消息都被全部订阅者 take+release（refs/mask 归零）再 SIGTERM，
  // 否则停止瞬间最后几条无人归还，refs_zero 会假失败。
  int drain_ok = 1;
  const std::uint64_t drain_deadline = w08::now_ms() + 10000;
  for (;;) {
    bool all_zero = true;
    for (std::uint64_t idx = 0; idx < kSlotCount; ++idx) {
      Slot* s = pub.slot_at(idx);
      if (__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE) != 0 ||
          __atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE) != 0) {
        all_zero = false;
        break;
      }
    }
    if (all_zero) break;
    if (w08::now_ms() >= drain_deadline) { drain_ok = 0; break; }
    w08::cpu_pause();
  }

  // 通知订阅者退出并汇总
  std::uint64_t consumed = 0, bad = 0;
  int child_ok = 1;
  for (int k = 0; k < subs; ++k) {
    ::kill(pids[k], SIGTERM);
    int st = 0;
    ::waitpid(pids[k], &st, 0);
    if (!(WIFEXITED(st) && WEXITSTATUS(st) == 0)) child_ok = 0;
    SubReport rep{};
    const ssize_t r = ::read(report_fd[k][0], &rep, sizeof(rep));
    ::close(report_fd[k][0]);
    if (r == sizeof(rep)) { consumed += rep.consumed; bad += rep.bad; }
    else child_ok = 0;
  }

  // 收尾后所有槽的 refs / holders_mask 必须归零
  int refs_zero = 1;
  for (std::uint64_t idx = 0; idx < kSlotCount; ++idx) {
    Slot* s = pub.slot_at(idx);
    if (__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE) != 0 ||
        __atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE) != 0) {
      refs_zero = 0;
    }
  }
  const int verify_ok = (bad == 0) ? 1 : 0;
  const int duration_ok = (elapsed_s >= seconds) ? 1 : 0;
  const int ok = child_ok && verify_ok && refs_zero && duration_ok && drain_ok;
  std::printf("stress: elapsed_s=%llu/%llu published=%llu consumed=%llu backpressure=%llu bad=%llu drain_ok=%d\n",
              static_cast<unsigned long long>(elapsed_s),
              static_cast<unsigned long long>(seconds),
              static_cast<unsigned long long>(published),
              static_cast<unsigned long long>(consumed),
              static_cast<unsigned long long>(backpressure),
              static_cast<unsigned long long>(bad), drain_ok);
  std::printf("RESULT: duration_ok=%d child_ok=%d verify_ok=%d refs_zero=%d drain_ok=%d exit=%d\n",
              duration_ok, child_ok, verify_ok, refs_zero, drain_ok, ok ? 0 : 1);
  return ok ? 0 : 1;
}