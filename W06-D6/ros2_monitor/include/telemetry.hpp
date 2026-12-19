#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "rcl_interfaces/msg/set_parameters_result.hpp"
#include "sensor_msgs/image_encodings.hpp"
#include "sensor_msgs/msg/image.hpp"
#include "sensor_msgs/msg/laser_scan.hpp"
#include "nav_msgs/msg/odometry.hpp"

// D5 原有：rosbag2 player 的回放控制服务（签名为 Humble 上游核实，见附录 C）。
#include "rosbag2_interfaces/srv/is_paused.hpp"
#include "rosbag2_interfaces/srv/get_rate.hpp"
#include "rosbag2_interfaces/srv/set_rate.hpp"
#include "rosbag2_interfaces/srv/seek.hpp"
#include "rosbag2_interfaces/srv/pause.hpp"
#include "rosbag2_interfaces/srv/resume.hpp"
#include "rosbag2_interfaces/srv/play_next.hpp"

// D6 核心优化 ①：SPSC 无锁环形缓存，替换 D5 的 mutex + vector 队列。
// 单生产者（executor 线程三个回调串行）+ 单消费者（GUI 线程），满足 SPSC 前提。
// 生产者只写 write_，消费者只写 read_，各自只 load 对方 —— 没有共享写，不需要锁。
// 容量取 2 的幂，用 & mask 代替 %（位运算比除法快）。
// 满则丢新帧并记 dropped_（背压）：生产者只写 write_、消费者只写 read_，
// 丢新只需 dropped_++ 后 return false、不碰 read_（守住 SPSC 单写者无锁）；
// 容量 256 远大于一次 UI tick 产量，正常不满，满是消费者阻塞的异常信号（详见教程 3.2）。
template<typename T, std::size_t Capacity>
class SpscRing {
 public:
  static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0,
                "Capacity must be a power of two");
  static constexpr std::size_t kMask = Capacity - 1;

  SpscRing() = default;

  // 生产者调用（executor 线程）。返回 false 表示队列满、本帧被丢弃。
  bool try_push(T value) {
    const std::uint64_t w = write_.load(std::memory_order_relaxed);
    const std::uint64_t r = read_.load(std::memory_order_acquire);
    if (w - r >= static_cast<std::uint64_t>(Capacity)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    slots_[w & kMask] = std::move(value);
    // release：保证槽位写入对消费者可见，消费者 acquire load write_ 后才能读到完整对象。
    write_.store(w + 1, std::memory_order_release);
    return true;
  }

  // 消费者调用（GUI 线程）。
  bool try_pop(T& out) {
    const std::uint64_t r = read_.load(std::memory_order_relaxed);
    if (r == write_.load(std::memory_order_acquire)) {
      return false;
    }
    out = std::move(slots_[r & kMask]);
    read_.store(r + 1, std::memory_order_release);
    return true;
  }

  std::uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }
  std::size_t capacity() const { return Capacity; }
  // 当前积压量：write - read。压测时观察它是否稳定在个位数（不积压）。
  std::size_t size() const {
    const std::uint64_t w = write_.load(std::memory_order_acquire);
    const std::uint64_t r = read_.load(std::memory_order_acquire);
    return static_cast<std::size_t>(w - r);
  }

 private:
  std::array<T, Capacity> slots_;
  alignas(64) std::atomic<std::uint64_t> write_{0};
  alignas(64) std::atomic<std::uint64_t> read_{0};
  alignas(64) std::atomic<std::uint64_t> dropped_{0};
};

// 图像帧单独共享，逐帧深拷一次，两线程只读共享（D1 design.md 第 3.2 节）。
struct ImageFrame {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t step{0};
  std::uint8_t encoding{255};
  std::vector<std::uint8_t> data;
};
using ImageFramePtr = std::shared_ptr<const ImageFrame>;

// 合并快照：三路回调各更新自己字段，推完整副本，避免曲线互相污染（D3 已修）。
// 保留 D5 全部字段：odom_stamp_ns / scan_stamp_ns 各路专属 stamp。
struct TelemetrySnapshot {
  std::int64_t stamp_ns{0};
  std::int64_t odom_stamp_ns{0};
  std::int64_t scan_stamp_ns{0};
  double odom_x{0.0};
  double odom_y{0.0};
  double odom_yaw{0.0};
  double vel_x{0.0};
  double vel_yaw{0.0};
  float scan_min_range{0.0F};
  std::size_t scan_readings{0};
  ImageFramePtr image;
  bool odom_online{false};
  bool scan_online{false};
  bool image_online{false};
  std::uint64_t dropped_frames{0};
};

// 回放命令（D5 保留）：GUI 线程写 atomic 槽，executor 线程取走后真正调 service。
enum class BagCommand : int {
  None = 0,
  TogglePause,
  SetRate,
  Seek,
  PlayNext,
};

class RosBridge {
 public:
  static constexpr int kDefaultTimeoutMs = 500;
  static constexpr std::size_t kQueueCapacity = 256;
  static constexpr const char* kPlayerNode = "/rosbag2_player";

  RosBridge()
      : node_(rclcpp::Node::make_shared("qt_monitor")) {
    node_->declare_parameter<int>("status_timeout_ms", kDefaultTimeoutMs);
    status_timeout_ms_.store(node_->get_parameter("status_timeout_ms").as_int());

    param_handle_ = node_->add_on_set_parameters_callback(
        [this](const std::vector<rclcpp::Parameter>& params)
            -> rcl_interfaces::msg::SetParametersResult {
          rcl_interfaces::msg::SetParametersResult result;
          result.successful = true;
          result.reason = "ok";
          for (const auto& p : params) {
            if (p.get_name() != "status_timeout_ms") {
              continue;
            }
            const int v = p.as_int();
            if (v < 100 || v > 5000) {
              result.successful = false;
              result.reason = "status_timeout_ms must be in [100, 5000]";
            } else {
              status_timeout_ms_.store(v);
            }
          }
          return result;
        });

    sub_odom_ = node_->create_subscription<nav_msgs::msg::Odometry>(
        "/odom", rclcpp::QoS(10),
        [this](const nav_msgs::msg::Odometry::SharedPtr msg) {
          const std::int64_t stamp = rclcpp::Time(msg->header.stamp, RCL_ROS_TIME).nanoseconds();
          noteFirstStamp(stamp);
          TelemetrySnapshot snap;
          {
            std::lock_guard<std::mutex> lock(merged_mutex_);
            merged_.stamp_ns = stamp;
            merged_.odom_stamp_ns = stamp;
            merged_.odom_x = msg->pose.pose.position.x;
            merged_.odom_y = msg->pose.pose.position.y;
            merged_.vel_x = msg->twist.twist.linear.x;
            merged_.vel_yaw = msg->twist.twist.angular.z;
            merged_.odom_online = true;
            snap = merged_;
          }
          markOdomAlive();
          queue_.try_push(std::move(snap));
        });

    sub_scan_ = node_->create_subscription<sensor_msgs::msg::LaserScan>(
        "/scan", rclcpp::SensorDataQoS(),
        [this](const sensor_msgs::msg::LaserScan::SharedPtr msg) {
          const std::int64_t stamp = rclcpp::Time(msg->header.stamp, RCL_ROS_TIME).nanoseconds();
          noteFirstStamp(stamp);
          TelemetrySnapshot snap;
          {
            std::lock_guard<std::mutex> lock(merged_mutex_);
            merged_.stamp_ns = stamp;
            merged_.scan_stamp_ns = stamp;
            merged_.scan_min_range = minRange(*msg);
            merged_.scan_readings = msg->ranges.size();
            merged_.scan_online = true;
            snap = merged_;
          }
          markScanAlive();
          queue_.try_push(std::move(snap));
        });

    sub_image_ = node_->create_subscription<sensor_msgs::msg::Image>(
        "/image_raw", rclcpp::SensorDataQoS(rclcpp::KeepLast(2)),
        [this](const sensor_msgs::msg::Image::SharedPtr msg) {
          ImageFramePtr frame = copyImage(*msg);
          if (!frame) {
            return;
          }
          const std::int64_t stamp = rclcpp::Time(msg->header.stamp, RCL_ROS_TIME).nanoseconds();
          noteFirstStamp(stamp);
          TelemetrySnapshot snap;
          {
            std::lock_guard<std::mutex> lock(merged_mutex_);
            merged_.stamp_ns = stamp;
            merged_.image = frame;
            merged_.image_online = true;
            snap = merged_;
          }
          markImageAlive();
          image_count_.fetch_add(1, std::memory_order_relaxed);
          queue_.try_push(std::move(snap));
        });

    cli_pause_ = node_->create_client<rosbag2_interfaces::srv::Pause>(
        std::string(kPlayerNode) + "/pause");
    cli_resume_ = node_->create_client<rosbag2_interfaces::srv::Resume>(
        std::string(kPlayerNode) + "/resume");
    cli_set_rate_ = node_->create_client<rosbag2_interfaces::srv::SetRate>(
        std::string(kPlayerNode) + "/set_rate");
    cli_seek_ = node_->create_client<rosbag2_interfaces::srv::Seek>(
        std::string(kPlayerNode) + "/seek");
    cli_play_next_ = node_->create_client<rosbag2_interfaces::srv::PlayNext>(
        std::string(kPlayerNode) + "/play_next");
    cli_is_paused_ = node_->create_client<rosbag2_interfaces::srv::IsPaused>(
        std::string(kPlayerNode) + "/is_paused");
    cli_get_rate_ = node_->create_client<rosbag2_interfaces::srv::GetRate>(
        std::string(kPlayerNode) + "/get_rate");
  }

  ~RosBridge() { stop(); }

  RosBridge(const RosBridge&) = delete;
  RosBridge& operator=(const RosBridge&) = delete;

  void start() {
    if (started_.exchange(true)) {
      return;
    }
    // D6 修复：把启动阶段的关键配置打一条 INFO，运行期可核对 QoS 与节点名，
    // 不必等出问题再翻源码。只打一次，不在高频路径。
    RCLCPP_INFO(node_->get_logger(), "qt_monitor started; %s", qosSummary());
    running_.store(true);
    thread_ = std::thread([this]() { spinLoop(); });
  }

  void stop() {
    running_.store(false);
    if (thread_.joinable()) {
      thread_.join();
    }
    started_.store(false);
  }

  // D6：GUI 一个 tick 内 drain 干净，只保留最后一条有效快照（批量刷新）。
  bool take(TelemetrySnapshot& out) { return queue_.try_pop(out); }
  std::uint64_t dropped() const { return queue_.dropped(); }
  std::size_t queueSize() const { return queue_.size(); }
  std::size_t queueCapacity() const { return queue_.capacity(); }

  void requestTimeoutMs(int v) { requested_timeout_ms_.store(v); }
  int statusTimeoutMs() const { return status_timeout_ms_.load(); }
  std::uint64_t imageCount() const { return image_count_.load(); }

  void requestBag(BagCommand cmd, double value = 0.0) {
    bag_value_.store(value, std::memory_order_relaxed);
    bag_cmd_.store(static_cast<int>(cmd), std::memory_order_release);
  }

  bool bagServiceReady() const {
    return cli_pause_ && cli_pause_->service_is_ready();
  }
  bool bagPaused() const { return bag_paused_.load(); }
  double bagRate() const { return bag_rate_.load(); }
  std::int64_t firstStampNs() const { return first_stamp_ns_.load(); }

  static const char* qosSummary() {
    return "/odom Reliable/10   /scan BestEffort/5   /image_raw BestEffort/2";
  }

  bool odomAlive(std::chrono::milliseconds timeout) const {
    return alive(last_odom_ms_.load(), timeout);
  }
  bool scanAlive(std::chrono::milliseconds timeout) const {
    return alive(last_scan_ms_.load(), timeout);
  }
  bool imageAlive(std::chrono::milliseconds timeout) const {
    return alive(last_image_ms_.load(), timeout);
  }

 private:
  static std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  static bool alive(std::int64_t last_ms, std::chrono::milliseconds timeout) {
    if (last_ms == 0) {
      return false;
    }
    return (nowMs() - last_ms) < timeout.count();
  }

  void noteFirstStamp(std::int64_t ns) {
    if (ns <= 0) {
      return;
    }
    std::int64_t expected = 0;
    first_stamp_ns_.compare_exchange_strong(expected, ns);
  }

  void markOdomAlive() { last_odom_ms_.store(nowMs()); }
  void markScanAlive() { last_scan_ms_.store(nowMs()); }
  void markImageAlive() { last_image_ms_.store(nowMs()); }

  static std::uint8_t encodingCode(const std::string& enc) {
    if (enc == sensor_msgs::image_encodings::RGB8) return 0;
    if (enc == sensor_msgs::image_encodings::BGR8) return 1;
    if (enc == sensor_msgs::image_encodings::MONO8) return 2;
    return 255;
  }

  static ImageFramePtr copyImage(const sensor_msgs::msg::Image& msg) {
    const std::uint8_t enc = encodingCode(msg.encoding);
    if (enc == 255 || msg.width == 0 || msg.height == 0 || msg.step == 0) {
      return nullptr;
    }
    const std::size_t need = static_cast<std::size_t>(msg.step) * msg.height;
    if (msg.data.size() < need) {
      return nullptr;
    }
    auto frame = std::make_shared<ImageFrame>();
    frame->width = msg.width;
    frame->height = msg.height;
    frame->step = msg.step;
    frame->encoding = enc;
    frame->data.assign(msg.data.begin(), msg.data.begin() + static_cast<std::ptrdiff_t>(need));
    return frame;
  }

  static float minRange(const sensor_msgs::msg::LaserScan& scan) {
    float best = scan.range_max > 0.0F ? scan.range_max : 100.0F;
    bool found = false;
    for (float r : scan.ranges) {
      if (!std::isfinite(r)) continue;
      if (r < scan.range_min || r > scan.range_max) continue;
      if (!found || r < best) {
        best = r;
        found = true;
      }
    }
    return found ? best : 0.0F;
  }

  void handleBagRequest() {
    const int raw = bag_cmd_.exchange(static_cast<int>(BagCommand::None),
                                      std::memory_order_acq_rel);
    if (raw == static_cast<int>(BagCommand::None)) {
      return;
    }
    const double value = bag_value_.load(std::memory_order_relaxed);

    switch (static_cast<BagCommand>(raw)) {
      case BagCommand::TogglePause:
        if (bag_paused_.load()) {
          if (cli_resume_ && cli_resume_->service_is_ready()) {
            cli_resume_->async_send_request(
                std::make_shared<rosbag2_interfaces::srv::Resume::Request>());
          }
        } else {
          if (cli_pause_ && cli_pause_->service_is_ready()) {
            cli_pause_->async_send_request(
                std::make_shared<rosbag2_interfaces::srv::Pause::Request>());
          }
        }
        break;

      case BagCommand::SetRate: {
        if (!cli_set_rate_ || !cli_set_rate_->service_is_ready() || !(value > 0.0)) {
          break;
        }
        auto req = std::make_shared<rosbag2_interfaces::srv::SetRate::Request>();
        req->rate = value;
        cli_set_rate_->async_send_request(req);
        break;
      }

      case BagCommand::Seek: {
        const std::int64_t first = first_stamp_ns_.load();
        if (!cli_seek_ || !cli_seek_->service_is_ready() || first <= 0) {
          break;
        }
        const std::int64_t target_ns = first + static_cast<std::int64_t>(value * 1e9);
        if (target_ns <= 0) {
          break;
        }
        auto req = std::make_shared<rosbag2_interfaces::srv::Seek::Request>();
        req->time.sec = static_cast<std::int32_t>(target_ns / 1000000000LL);
        req->time.nanosec = static_cast<std::uint32_t>(target_ns % 1000000000LL);
        cli_seek_->async_send_request(req);
        break;
      }

      case BagCommand::PlayNext:
        if (cli_play_next_ && cli_play_next_->service_is_ready()) {
          cli_play_next_->async_send_request(
              std::make_shared<rosbag2_interfaces::srv::PlayNext::Request>());
        }
        break;

      case BagCommand::None:
        break;
    }
  }

  void pollBagState() {
    if (cli_is_paused_ && cli_is_paused_->service_is_ready()) {
      cli_is_paused_->async_send_request(
          std::make_shared<rosbag2_interfaces::srv::IsPaused::Request>(),
          [this](rclcpp::Client<rosbag2_interfaces::srv::IsPaused>::SharedFuture fut) {
            try {
              bag_paused_.store(fut.get()->paused);
            } catch (const std::exception & e) {
              // D6 修复：原空 catch 让"服务调用失败"完全不可观测。
              // 高频 polling 路径必须节流，否则 200ms 一条刷屏。
              RCLCPP_WARN_THROTTLE(
                node_->get_logger(), *node_->get_clock(), 2000,
                "IsPaused service failed: %s", e.what());
            }
          });
    }
    if (cli_get_rate_ && cli_get_rate_->service_is_ready()) {
      cli_get_rate_->async_send_request(
          std::make_shared<rosbag2_interfaces::srv::GetRate::Request>(),
          [this](rclcpp::Client<rosbag2_interfaces::srv::GetRate>::SharedFuture fut) {
            try {
              bag_rate_.store(static_cast<double>(fut.get()->rate));
            } catch (const std::exception & e) {
              // D6 修复：同 IsPaused，空 catch 改节流 WARN。
              RCLCPP_WARN_THROTTLE(
                node_->get_logger(), *node_->get_clock(), 2000,
                "GetRate service failed: %s", e.what());
            }
          });
    }
  }

  void spinLoop() {
    rclcpp::executors::SingleThreadedExecutor executor;
    executor.add_node(node_);
    int poll_tick = 0;
    while (running_.load() && rclcpp::ok()) {
      const int req = requested_timeout_ms_.exchange(-1);
      if (req >= 0) {
        // D4 自查修复（唯一"必须改"项）：参数回调对 [100,5000] 之外的值
        // 返回 successful=false，set_parameter 会抛异常；不捕获会让 executor
        // 线程静默死亡，而 running_ 仍为 true —— 界面"假在线"。
        // 捕获后打节流 WARN，让故障可见；失败即丢弃本次请求，不重试。
        // 注意：requested_timeout_ms_ 已被上面的 exchange(-1) 复位，
        // catch 里无需再写复位（原教程"失败复位"的说法是多余的）。
        try {
          node_->set_parameter(rclcpp::Parameter("status_timeout_ms", req));
        } catch (const std::exception & e) {
          RCLCPP_WARN_THROTTLE(
            node_->get_logger(), *node_->get_clock(), 2000,
            "set_parameter(status_timeout_ms=%d) failed: %s", req, e.what());
        }
      }
      handleBagRequest();
      if (++poll_tick % 5 == 0) {
        pollBagState();
      }
      executor.spin_some(std::chrono::milliseconds(100));
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr sub_odom_;
  rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr sub_scan_;
  rclcpp::Subscription<sensor_msgs::msg::Image>::SharedPtr sub_image_;
  SpscRing<TelemetrySnapshot, kQueueCapacity> queue_;
  TelemetrySnapshot merged_;
  std::mutex merged_mutex_;

  rclcpp::node_interfaces::OnSetParametersCallbackHandle::SharedPtr param_handle_;
  std::atomic<int> status_timeout_ms_{kDefaultTimeoutMs};
  std::atomic<int> requested_timeout_ms_{-1};
  std::atomic<std::uint64_t> image_count_{0};

  rclcpp::Client<rosbag2_interfaces::srv::Pause>::SharedPtr cli_pause_;
  rclcpp::Client<rosbag2_interfaces::srv::Resume>::SharedPtr cli_resume_;
  rclcpp::Client<rosbag2_interfaces::srv::SetRate>::SharedPtr cli_set_rate_;
  rclcpp::Client<rosbag2_interfaces::srv::Seek>::SharedPtr cli_seek_;
  rclcpp::Client<rosbag2_interfaces::srv::PlayNext>::SharedPtr cli_play_next_;
  rclcpp::Client<rosbag2_interfaces::srv::IsPaused>::SharedPtr cli_is_paused_;
  rclcpp::Client<rosbag2_interfaces::srv::GetRate>::SharedPtr cli_get_rate_;
  std::atomic<int> bag_cmd_{static_cast<int>(BagCommand::None)};
  std::atomic<double> bag_value_{0.0};
  std::atomic<bool> bag_paused_{false};
  std::atomic<double> bag_rate_{1.0};
  std::atomic<std::int64_t> first_stamp_ns_{0};

  std::atomic<bool> started_{false};
  std::atomic<bool> running_{false};
  std::atomic<std::int64_t> last_odom_ms_{0};
  std::atomic<std::int64_t> last_scan_ms_{0};
  std::atomic<std::int64_t> last_image_ms_{0};
  std::thread thread_;
};
