// W09-D3 组 A 基线：ROS 2 默认 DDS（UDP/TCP loopback）+ sensor_msgs/msg/Image
// 口径：W09-D1 protocol.md v1.1、W09-D2 payload_spec.md v1.0，serialization=on
//   t_pub 紧邻 publish() 前取 steady_clock 并写进 Image.data 前 8 字节；
//   t_sub 在订阅回调入口紧邻取，DDS 内部序列化/反序列化完整落在延迟窗口内。
//   fork 之前绝不调用 rclcpp::init，父子各自初始化独立 DDS 上下文。
#include "frame_codec.hpp"

#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/image.hpp>

#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {
constexpr std::uint64_t kMetaBytes = 16;  // t_pub 8 B + seq 8 B
constexpr std::uint64_t kPixelPayloadBytes = w09::kPixelBytes - kMetaBytes;
constexpr int kRunTimeoutMs = 600000;   // 整轮截止 10 min：2.76 MB × 10500 帧走默认 DDS UDP 分片约需 3.5 min
constexpr int kReadTimeoutMs = 60000;   // 单帧 pipe 回传停顿阈值 60 s：区分「慢」与「子进程已死」
constexpr const char* kTopic = "/bench/image";

struct Sample {
  std::uint64_t seq;
  std::uint64_t lat_ns;
  std::uint64_t size;
};

std::uint64_t parse_u64(const char* s, std::uint64_t def) noexcept {
  if (s == nullptr || s[0] == '\0') return def;
  char* end = nullptr;
  const unsigned long long v = std::strtoull(s, &end, 10);
  return (end != s && *end == '\0') ? static_cast<std::uint64_t>(v) : def;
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

bool timed_read_exact(int fd, void* buf, std::size_t n, int timeout_ms) noexcept {
  char* p = static_cast<char*>(buf);
  std::size_t got = 0;
  while (got < n) {
    pollfd pfd{fd, POLLIN, 0};
    const int r = ::poll(&pfd, 1, timeout_ms);
    if (r <= 0) return false;
    const ssize_t k = ::read(fd, p + got, n - got);
    if (k <= 0) return false;
    got += static_cast<std::size_t>(k);
  }
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  std::uint64_t frames = 10000;
  std::uint64_t warmup = 500;
  const char* output = "bench/run.csv";
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--frames=", 9) == 0) frames = parse_u64(argv[i] + 9, frames);
    else if (std::strncmp(argv[i], "--warmup=", 9) == 0) warmup = parse_u64(argv[i] + 9, warmup);
    else if (std::strncmp(argv[i], "--output=", 9) == 0) output = argv[i] + 9;
  }
  if (frames == 0) {
    std::fprintf(stderr, "param error: frames>=1\n");
    return 2;
  }
  const std::uint64_t total = warmup + frames;

  // 关键：fork 前不初始化 ROS 2，避免子进程继承父进程 DDS 上下文
  int pipefd[2];
  if (::pipe(pipefd) != 0) { std::perror("pipe"); return 1; }
  FILE* csv = std::fopen(output, "w");
  if (csv == nullptr) { std::perror("fopen csv (先 mkdir -p 输出目录)"); return 2; }
  std::fprintf(csv, "frame,latency_ns,payload_size\n");

  const pid_t pid = ::fork();
  if (pid < 0) { std::perror("fork"); std::fclose(csv); return 1; }

  if (pid == 0) {
    // 子进程：订阅端（单线程 spin_some，回调内同步写 pipe 回传样本）
    ::close(pipefd[0]);
    rclcpp::init(0, nullptr);
    const auto node = std::make_shared<rclcpp::Node>("dds_bench_sub");
    const auto qos = rclcpp::QoS(rclcpp::KeepLast(1)).reliable();
    std::uint64_t expected = 0;
    int ok = 1;
    auto sub = node->create_subscription<sensor_msgs::msg::Image>(
        kTopic, qos,
        [&](const sensor_msgs::msg::Image::SharedPtr msg) {
          const std::uint64_t t_sub = w09::now_ns();  // 紧邻 take 回调入口
          std::uint64_t t_pub = 0;
          std::uint64_t seq = 0;
          if (msg->data.size() != w09::kPixelBytes) { ok = 0; return; }
          std::memcpy(&t_pub, msg->data.data(), sizeof(t_pub));
          std::memcpy(&seq, msg->data.data() + 8, sizeof(seq));
          if (t_pub == 0 || seq != expected || t_sub < t_pub ||
              !w09::check_pixels(msg->data.data() + kMetaBytes, kPixelPayloadBytes, seq)) {
            ok = 0;
          }
          const std::uint64_t lat = (t_sub >= t_pub) ? (t_sub - t_pub) : 0;
          const Sample s{seq, lat, w09::kPixelBytes};
          if (!write_exact(pipefd[1], &s, sizeof(s))) ok = 0;
          ++expected;
        });
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kRunTimeoutMs);
    while (rclcpp::ok() && expected < total &&
           std::chrono::steady_clock::now() < deadline) {
      rclcpp::spin_some(node);
    }
    const int code = (ok && expected == total) ? 0 : 1;
    ::close(pipefd[1]);
    rclcpp::shutdown();
    ::_exit(code);  // 跳过析构，避免与父进程共享 DDS 上下文
  }

  // 父进程：发布端
  ::close(pipefd[1]);
  rclcpp::init(0, nullptr);
  const auto node = std::make_shared<rclcpp::Node>("dds_bench_pub");
  const auto qos = rclcpp::QoS(rclcpp::KeepLast(1)).reliable();
  const auto pub = node->create_publisher<sensor_msgs::msg::Image>(kTopic, qos);

  const auto ready_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (pub->get_subscription_count() < 1 &&
         std::chrono::steady_clock::now() < ready_deadline) {
    rclcpp::spin_some(node);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  int pub_ok = (pub->get_subscription_count() >= 1) ? 1 : 0;

  sensor_msgs::msg::Image msg;
  msg.height = w09::kHeight;
  msg.width = w09::kWidth;
  msg.encoding = "rgb8";
  msg.is_bigendian = 0;
  msg.step = w09::kWidth * w09::kChannels;  // 3840
  msg.data.resize(w09::kPixelBytes);        // 2764800 = step * height，只分配一次

  std::uint64_t bad = 0;
  std::uint64_t written = 0;
  for (std::uint64_t seq = 0; pub_ok && seq < total; ++seq) {
    const std::uint64_t t_pub = w09::now_ns();  // 紧邻 publish 前，DDS 序列化在 publish 内部
    std::memcpy(msg.data.data(), &t_pub, sizeof(t_pub));
    std::memcpy(msg.data.data() + 8, &seq, sizeof(seq));
    w09::fill_pixels(msg.data.data() + kMetaBytes, kPixelPayloadBytes, seq);
    pub->publish(msg);
    Sample s{0, 0, 0};
    if (!timed_read_exact(pipefd[0], &s, sizeof(s), kReadTimeoutMs)) { pub_ok = 0; break; }
    if (s.seq != seq || s.lat_ns == 0 || s.size != w09::kPixelBytes) ++bad;
    if (seq >= warmup) {
      std::fprintf(csv, "%llu,%llu,%llu\n",
                   static_cast<unsigned long long>(seq - warmup),
                   static_cast<unsigned long long>(s.lat_ns),
                   static_cast<unsigned long long>(s.size));
      ++written;
    }
  }

  int st = 0;
  if (pub_ok == 0) ::kill(pid, SIGKILL);
  ::waitpid(pid, &st, 0);
  ::close(pipefd[0]);
  std::fclose(csv);
  const int child_ok = (pub_ok && WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : 0;
  const int ok = pub_ok && child_ok && bad == 0 && written == frames ? 1 : 0;
  rclcpp::shutdown();
  std::printf("dds_bench: warmup=%llu frames=%llu samples=%llu bad=%llu serialization=on\n",
              static_cast<unsigned long long>(warmup),
              static_cast<unsigned long long>(frames),
              static_cast<unsigned long long>(written),
              static_cast<unsigned long long>(bad));
  std::printf("RESULT: bench_ok=%d exit=%d csv=%s\n", ok, ok ? 0 : 1, output);
  return ok ? 0 : 1;
}