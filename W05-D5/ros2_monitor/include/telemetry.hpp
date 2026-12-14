#pragma once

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

// D5 新增：rosbag2 player 的回放控制服务（签名为 Humble 上游核实，见附录 C）。
#include "rosbag2_interfaces/srv/is_paused.hpp"
#include "rosbag2_interfaces/srv/get_rate.hpp"
#include "rosbag2_interfaces/srv/set_rate.hpp"
#include "rosbag2_interfaces/srv/seek.hpp"
#include "rosbag2_interfaces/srv/pause.hpp"
#include "rosbag2_interfaces/srv/resume.hpp"
#include "rosbag2_interfaces/srv/play_next.hpp"

// 最新值缓存（W05-D1 design.md 第 4 节）：SPSC、有界、满则覆盖最旧、非阻塞。
template<typename T>
class LatestValueQueue {
 public:
  explicit LatestValueQueue(std::size_t capacity)
      : buf_(capacity > 0 ? capacity : 1) {}

  void try_push(T value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (count_ == buf_.size()) {
      head_ = (head_ + 1) % buf_.size();
      --count_;
      ++dropped_;
    }
    buf_[(head_ + count_) % buf_.size()] = std::move(value);
    ++count_;
  }

  bool try_pop(T& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (count_ == 0) {
      return false;
    }
    out = std::move(buf_[head_]);
    head_ = (head_ + 1) % buf_.size();
    --count_;
    return true;
  }

  std::uint64_t dropped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
  }

 private:
  std::vector<T> buf_;
  std::size_t head_{0};
  std::size_t count_{0};
  std::uint64_t dropped_{0};
  mutable std::mutex mutex_;
};

// D1 design.md 第 3.2 节：图像帧单独共享，逐帧深拷一次，两线程只读共享。
struct ImageFrame {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t step{0};
  std::uint8_t encoding{255};
  std::vector<std::uint8_t> data;
};
using ImageFramePtr = std::shared_ptr<const ImageFrame>;

// 合并快照：三路回调各更新自己字段，推完整副本，避免曲线互相污染（D3 已修）。
// D5 保留 D4 全部字段，只新增 odom_stamp_ns / scan_stamp_ns：
// 各路用自己的 stamp 画自己的曲线，别拿"最后一个到达"的 stamp_ns 混用。
struct TelemetrySnapshot {
  std::int64_t stamp_ns{0};          // 最后到达消息的 stamp（D4 原有，保留）
  std::int64_t odom_stamp_ns{0};     // D5 新增：/odom 自己的 stamp
  std::int64_t scan_stamp_ns{0};     // D5 新增：/scan 自己的 stamp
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

// 回放命令：GUI 线程写 atomic 槽，executor 线程取走后真正调 service。
enum class BagCommand : int {
  None = 0,
  TogglePause,  // 按当前 pause 状态决定 pause 还是 resume
  SetRate,      // 参数：倍率（>0），来自 set_rate 服务的 bool success 回执可查合法性
  Seek,         // 参数：相对「第一条消息 stamp」的秒数
  PlayNext,     // 暂停状态下推进一步（现场问题定位用）
};

class RosBridge {
 public:
  static constexpr int kDefaultTimeoutMs = 500;
  // ros2 bag play 启动的 player 默认节点名；服务名是相对于节点的 ~/xxx，
  // 展开后即 /rosbag2_player/pause。若你的 player 节点名不同，用 ros2 service list 查后改这里。
  static constexpr const char* kPlayerNode = "/rosbag2_player";

  RosBridge()
      : node_(rclcpp::Node::make_shared("qt_monitor")),
        queue_(4) {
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
            merged_.odom_stamp_ns = stamp;  // D5：本路专属 stamp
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
            merged_.scan_stamp_ns = stamp;  // D5：本路专属 stamp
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

    // D5：回放控制 service client。创建 client 不要求服务已在，service_is_ready() 再判在线。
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

  bool take(TelemetrySnapshot& out) { return queue_.try_pop(out); }
  std::uint64_t dropped() const { return queue_.dropped(); }

  void requestTimeoutMs(int v) { requested_timeout_ms_.store(v); }
  int statusTimeoutMs() const { return status_timeout_ms_.load(); }
  std::uint64_t imageCount() const { return image_count_.load(); }

  // D5：GUI 线程只写请求槽。先写参数再写命令，executor 端先 exchange 命令再读参数，
  // 保证命令取到时参数已是本次值（单写单读 + 原子，不需要锁）。
  void requestBag(BagCommand cmd, double value = 0.0) {
    bag_value_.store(value, std::memory_order_relaxed);
    bag_cmd_.store(static_cast<int>(cmd), std::memory_order_release);
  }

  bool bagServiceReady() const {
    return cli_pause_ && cli_pause_->service_is_ready();
  }
  bool bagPaused() const { return bag_paused_.load(); }
  double bagRate() const { return bag_rate_.load(); }

  // 曲线横轴的基准：第一条到达消息的 stamp（回放时就是 bag 起点附近）。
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

  // GUI 的请求在 executor 线程落地；服务不可用时跳过，UI 的 "offline" 由 bagServiceReady() 提示。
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
          break;  // 没收到任何消息就没有时间基准，不瞎跳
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

  // 每 5 轮 spin（约 500ms）回读一次 paused/rate，回调在 executor 线程写 atomic。
  void pollBagState() {
    if (cli_is_paused_ && cli_is_paused_->service_is_ready()) {
      cli_is_paused_->async_send_request(
          std::make_shared<rosbag2_interfaces::srv::IsPaused::Request>(),
          [this](rclcpp::Client<rosbag2_interfaces::srv::IsPaused>::SharedFuture fut) {
            try {
              bag_paused_.store(fut.get()->paused);
            } catch (const std::exception&) {
              // 服务异常时保持上次状态，UI 仍显示 offline 由 bagServiceReady() 决定
            }
          });
    }
    if (cli_get_rate_ && cli_get_rate_->service_is_ready()) {
      cli_get_rate_->async_send_request(
          std::make_shared<rosbag2_interfaces::srv::GetRate::Request>(),
          [this](rclcpp::Client<rosbag2_interfaces::srv::GetRate>::SharedFuture fut) {
            try {
              bag_rate_.store(static_cast<double>(fut.get()->rate));
            } catch (const std::exception&) {
              // 同上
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
        node_->set_parameter(rclcpp::Parameter("status_timeout_ms", req));
      }
      handleBagRequest();                    // 先发请求
      if (++poll_tick % 5 == 0) {
        pollBagState();                      // 再回读状态（异步，响应由下面 spin_some 处理）
      }
      executor.spin_some(std::chrono::milliseconds(100));
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr sub_odom_;
  rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr sub_scan_;
  rclcpp::Subscription<sensor_msgs::msg::Image>::SharedPtr sub_image_;
  LatestValueQueue<TelemetrySnapshot> queue_;
  TelemetrySnapshot merged_;
  std::mutex merged_mutex_;

  rclcpp::node_interfaces::OnSetParametersCallbackHandle::SharedPtr param_handle_;
  std::atomic<int> status_timeout_ms_{kDefaultTimeoutMs};
  std::atomic<int> requested_timeout_ms_{-1};
  std::atomic<std::uint64_t> image_count_{0};

  // D5：回放控制 clients + 请求槽 + 状态缓存 + 时间基准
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
