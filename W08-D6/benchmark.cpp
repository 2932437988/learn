// W08-D6 可重复运行的 benchmark 脚手架：采集跨进程端到端延迟原始样本（csv）
// 编译运行（Ubuntu 22.04）：
//   cd ~/yyx/W08-D6 && mkdir -p bench
//   g++ -std=c++17 -O2 -Wall -Wextra benchmark.cpp -o benchmark -lrt
//   ./benchmark --frames=10000 --warmup=500 --payload=4096 --output=bench/run1.csv
// 口径：payload 前 8 字节写 steady_clock 打点（ns），订阅者 take 后立即打点求差；
//       含 memcpy 与跨进程可见性，不含序列化。只输出原始样本，统计口径留给 W09-D1 定义。
#include "publisher.hpp"
#include "subscriber.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr const char* kSeg = "/w08d6_bench";
struct Sample {
  std::uint64_t seq;
  std::uint64_t lat_ns;
  std::uint64_t size;
};

std::uint64_t now_ns() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::uint64_t parse_u64(const char* s, std::uint64_t def) noexcept {
  if (s == nullptr || s[0] == '\0') return def;
  char* end = nullptr;
  const unsigned long long v = std::strtoull(s, &end, 10);
  return (end != s && *end == '\0') ? static_cast<std::uint64_t>(v) : def;
}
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
bool read_exact(int fd, void* buf, std::size_t n) noexcept {
  char* p = static_cast<char*>(buf);
  std::size_t got = 0;
  while (got < n) {
    const ssize_t r = ::read(fd, p + got, n - got);
    if (r <= 0) return false;
    got += static_cast<std::size_t>(r);
  }
  return true;
}
bool write_exact(int fd, const void* buf, std::size_t n) noexcept {
  const char* p = static_cast<const char*>(buf);
  std::size_t sent = 0;
  while (sent < n) {
    const ssize_t w = ::write(fd, p + sent, n - sent);
    if (w <= 0) return false;
    sent += static_cast<std::size_t>(w);
  }
  return true;
}
std::uint32_t registered_count(Header* hdr) {
  std::uint32_t n = 0;
  for (std::uint32_t i = 0; i < kMaxSubscribers; ++i) {
    if (__atomic_load_n(&hdr->sub_pids[i], __ATOMIC_ACQUIRE) != 0u) ++n;
  }
  return n;
}
}  // namespace

int main(int argc, char** argv) {
  std::uint64_t frames = 10000;
  std::uint64_t warmup = 500;
  std::uint64_t payload = 4096;
  const char* output = "bench/run.csv";
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--frames=", 9) == 0) frames = parse_u64(argv[i] + 9, frames);
    else if (std::strncmp(argv[i], "--warmup=", 9) == 0) warmup = parse_u64(argv[i] + 9, warmup);
    else if (std::strncmp(argv[i], "--payload=", 10) == 0) payload = parse_u64(argv[i] + 10, payload);
    else if (std::strncmp(argv[i], "--output=", 9) == 0) output = argv[i] + 9;
  }
  if (frames == 0 || payload < 8 || payload > kMaxPayload) {
    std::fprintf(stderr, "param error: frames>=1, 8<=payload<=%llu\n",
                 static_cast<unsigned long long>(kMaxPayload));
    return 2;
  }
  const std::uint64_t total = warmup + frames;
  FILE* csv = std::fopen(output, "w");
  if (csv == nullptr) { std::perror("fopen csv (先 mkdir -p bench)"); return 2; }
  std::fprintf(csv, "frame,latency_ns,payload_size\n");

  int pipefd[2];
  if (::pipe(pipefd) != 0) { std::perror("pipe"); std::fclose(csv); return 1; }

  Publisher pub;
  if (!pub.create(kSeg)) { std::fclose(csv); return 1; }

  const pid_t pid = ::fork();
  if (pid < 0) { std::perror("fork"); std::fclose(csv); return 1; }
  if (pid == 0) {
    ::close(pipefd[0]);
    int ok = 1;
    {
      Subscriber sub;
      if (!sub.attach_wait(kSeg, 3000)) ok = 0;
      const std::uint64_t deadline = w08::now_ms() + 120000;
      std::uint64_t done = 0;
      while (ok && done < total && w08::now_ms() < deadline) {
        std::uint64_t h = 0;
        if (!sub.next_handle(&h)) { w08::cpu_pause(); continue; }
        const void* data = nullptr;
        std::uint64_t sz = 0;
        if (!sub.take(h, &data, &sz)) { w08::cpu_pause(); continue; }
        if (sz != payload) { ok = 0; }
        std::uint64_t t_pub = 0;
        std::memcpy(&t_pub, data, sizeof(t_pub));
        const std::uint64_t t_sub = now_ns();
        const std::uint64_t lat = (t_pub != 0 && t_sub >= t_pub) ? (t_sub - t_pub) : 0;
        if (t_pub == 0 || t_sub < t_pub ||
            !check_pattern(static_cast<const char*>(data) + 8, sz - 8, done)) {
          ok = 0;
        }
        const Sample s{done, lat, sz};
        if (!write_exact(pipefd[1], &s, sizeof(s))) ok = 0;
        sub.release(h);
        sub.commit_read();
        ++done;
      }
      if (done != total) ok = 0;
    }  // ~Subscriber 退登记 + 清锁文件
    ::close(pipefd[1]);
    ::_exit(ok ? 0 : 1);  // 跳过 ~Publisher，避免误删父进程的段
  }

  ::close(pipefd[1]);
  const std::uint64_t reg_deadline = w08::now_ms() + 3000;
  while (registered_count(pub.header()) < 1 && w08::now_ms() < reg_deadline) {
    w08::cpu_pause();
  }
  pub.set_subscriber_count(1);
  char buf[kMaxPayload];

  std::uint64_t backpressure = 0;
  std::uint64_t bad = 0;
  std::uint64_t written = 0;
  int pub_ok = (registered_count(pub.header()) == 1) ? 1 : 0;
  std::uint64_t seq = 0;
  while (seq < total) {
    const std::uint64_t t_pub = now_ns();
    std::memcpy(buf, &t_pub, sizeof(t_pub));
    fill_pattern(buf + 8, payload - 8, seq);
    const std::uint64_t h = pub.publish(buf, payload);
    if (h == kInvalidHandle) {
      ++backpressure;
      if (backpressure > 10000000) { pub_ok = 0; break; }
      continue;  // 同一 seq 重试，不写样本，避免与订阅者样本错位
    }
    Sample s{};
    if (!read_exact(pipefd[0], &s, sizeof(s))) { pub_ok = 0; break; }
    if (s.seq != seq || s.lat_ns == 0 || s.size != payload) ++bad;
    if (seq >= warmup) {
      std::fprintf(csv, "%llu,%llu,%llu\n",
                   static_cast<unsigned long long>(seq - warmup),
                   static_cast<unsigned long long>(s.lat_ns),
                   static_cast<unsigned long long>(s.size));
      ++written;
    }
    ++seq;
  }

  // drain：等所有槽 refs / holders_mask 归零再等子进程
  const std::uint64_t drain_deadline = w08::now_ms() + 10000;
  int drain_ok = 0;
  while (w08::now_ms() < drain_deadline) {
    drain_ok = 1;
    for (std::uint64_t idx = 0; idx < kSlotCount; ++idx) {
      Slot* s = pub.slot_at(idx);
      if (__atomic_load_n(&s->refs, __ATOMIC_ACQUIRE) != 0 ||
          __atomic_load_n(&s->holders_mask, __ATOMIC_ACQUIRE) != 0) {
        drain_ok = 0;
        break;
      }
    }
    if (drain_ok) break;
    w08::cpu_pause();
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  ::close(pipefd[0]);
  std::fclose(csv);
  const int child_ok = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : 0;
  const int ok = pub_ok && child_ok && drain_ok && bad == 0 &&
                 written == frames ? 1 : 0;
  std::printf("bench: warmup=%llu frames=%llu samples=%llu bad=%llu backpressure=%llu drain_ok=%d\n",
              static_cast<unsigned long long>(warmup),
              static_cast<unsigned long long>(frames),
              static_cast<unsigned long long>(written),
              static_cast<unsigned long long>(bad),
              static_cast<unsigned long long>(backpressure), drain_ok);
  std::printf("RESULT: bench_ok=%d exit=%d csv=%s\n", ok, ok ? 0 : 1, output);
  return ok ? 0 : 1;
}