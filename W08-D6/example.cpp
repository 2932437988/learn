// W08-D6 最小跨进程零拷贝示例：先订阅后发布 + 变长消息 + 读完归还
// 编译运行（Ubuntu 22.04）：
//   cd ~/yyx/W08-D6 && g++ -std=c++17 -O2 -Wall -Wextra example.cpp -o example -lrt
//   ./example
// 判据：RESULT: example_ok=1 exit=0
#include "publisher.hpp"
#include "subscriber.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

namespace {
constexpr const char* kSeg = "/w08d6_example";
constexpr std::uint64_t kMsgs = 5;

void fill_pattern(char* p, std::uint64_t n, std::uint64_t seq) {
  for (std::uint64_t i = 0; i < n; ++i) {
    p[i] = static_cast<char>((seq * 131 + i * 17 + 7) & 0x7f);
  }
}
bool check_pattern(const char* p, std::uint64_t n, std::uint64_t seq) {
  for (std::uint64_t i = 0; i < n; ++i) {
    if (p[i] != static_cast<char>((seq * 131 + i * 17 + 7) & 0x7f)) return false;
  }
  return true;
}
std::uint64_t payload_size_of(std::uint64_t seq) { return 100 + seq * 100; }
std::uint32_t registered_count(Header* hdr) {
  std::uint32_t n = 0;
  for (std::uint32_t i = 0; i < kMaxSubscribers; ++i) {
    if (__atomic_load_n(&hdr->sub_pids[i], __ATOMIC_ACQUIRE) != 0u) ++n;
  }
  return n;
}
}  // namespace

int main() {
  int pipefd[2];
  if (::pipe(pipefd) != 0) { std::perror("pipe"); return 1; }

  Publisher pub;
  if (!pub.create(kSeg)) return 1;

  const pid_t pid = ::fork();
  if (pid < 0) { std::perror("fork"); return 1; }
  if (pid == 0) {
    ::close(pipefd[0]);
    int ok = 1;
    {
      Subscriber sub;
      if (!sub.attach_wait(kSeg, 3000)) ok = 0;
      const std::uint64_t deadline = w08::now_ms() + 5000;
      std::uint64_t done = 0;
      while (ok && done < kMsgs && w08::now_ms() < deadline) {
        std::uint64_t h = 0;
        if (!sub.next_handle(&h)) { w08::cpu_pause(); continue; }
        const void* data = nullptr;
        std::uint64_t sz = 0;
        if (!sub.take(h, &data, &sz)) { w08::cpu_pause(); continue; }
        const int zero_copy =
            (data == static_cast<const void*>(
                         static_cast<const char*>(sub.base()) +
                         sub.slot_of_handle(h)->payload_offset)) ? 1 : 0;
        const int content_ok = (sz == payload_size_of(done) &&
                                check_pattern(static_cast<const char*>(data), sz, done)) ? 1 : 0;
        std::printf("child: seq=%llu size=%llu zero_copy=%d\n",
                    static_cast<unsigned long long>(done),
                    static_cast<unsigned long long>(sz), zero_copy && content_ok ? 1 : 0);
        std::fflush(stdout);
        sub.release(h);
        sub.commit_read();
        if (!zero_copy || !content_ok) ok = 0;
        ++done;
      }
      if (done != kMsgs) ok = 0;
    }  // ~Subscriber 退登记 + 清 flock 锁文件
    const char byte = static_cast<char>(ok ? '1' : '0');
    ssize_t w = ::write(pipefd[1], &byte, 1);
    (void)w;
    ::close(pipefd[1]);
    ::_exit(0);  // 跳过 ~Publisher，避免误删父进程的段
  }

  ::close(pipefd[1]);
  // 等子进程登记完成再设订阅者数并发布（握手代替 sleep 赌调度）
  const std::uint64_t reg_deadline = w08::now_ms() + 3000;
  while (registered_count(pub.header()) < 1 && w08::now_ms() < reg_deadline) {
    w08::cpu_pause();
  }
  pub.set_subscriber_count(1);
  char buf[kMaxPayload];
  int pub_ok = (registered_count(pub.header()) == 1) ? 1 : 0;
  for (std::uint64_t seq = 0; seq < kMsgs; ++seq) {
    const std::uint64_t sz = payload_size_of(seq);
    fill_pattern(buf, sz, seq);
    if (pub.publish(buf, sz) == kInvalidHandle) pub_ok = 0;
  }

  // drain：等模型 A 在途账本全部归还再等子进程退出
  const std::uint64_t drain_deadline = w08::now_ms() + 5000;
  int refs_zero = 0;
  while (w08::now_ms() < drain_deadline) {
    refs_zero = 1;
    for (std::uint64_t idx = 0; idx < kMsgs; ++idx) {
      Slot* s = pub.slot_at(idx);
      if (__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE) != 0 ||
          __atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE) != 0) {
        refs_zero = 0;
        break;
      }
    }
    if (refs_zero) break;
    w08::cpu_pause();
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  char child_byte = '0';
  ssize_t r = ::read(pipefd[0], &child_byte, 1);
  ::close(pipefd[0]);
  const int child_ok = (r == 1 && child_byte == '1') ? 1 : 0;
  const int ok = pub_ok && child_ok && refs_zero ? 1 : 0;
  std::printf("RESULT: example_ok=%d exit=%d\n", ok, ok ? 0 : 1);
  return ok ? 0 : 1;
}