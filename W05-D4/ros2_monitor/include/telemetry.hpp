#pragma once

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
// encoding 用 uint8 枚举，和 design.md 一致：0=rgb8, 1=bgr8, 2=mono8, 255=不支持。
struct ImageFrame {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t step{0};            // 每行完整字节数（含对齐 padding），来自 Image.msg.step
  std::uint8_t encoding{255};
  std::vector<std::uint8_t> data;
};
using ImageFramePtr = std::shared_ptr<const ImageFrame>;

// 合并快照：三路回调各更新自己字段，推完整副本，避免曲线互相污染（D3 已修）。
struct TelemetrySnapshot {
  std::int64_t stamp_ns{0};
  double odom_x{0.0};
  double odom_y{0.0};
  double odom_yaw{0.0};
  double vel_x{0.0};
  double vel_yaw{0.0};
  float scan_min_range{0.0F};
  std::size_t scan_readings{0};
  ImageFramePtr image;              // 空表示这一帧没有新图像
  bool odom_online{false};
  bool scan_online{false};
  bool image_online{false};
  std::uint64_t dropped_frames{0};
};

// 纯 C++ 桥接类，不继承 QObject（同 D2/D3）。
// QoS 按 D1 第 7 节决策表：/odom reliable depth10；/scan best effort depth5；
// /image_raw best effort depth2（单帧大，可靠重传只会堆延迟）。
class RosBridge {
 public:
  static constexpr int kDefaultTimeoutMs = 500;

  RosBridge()
      : node_(rclcpp::Node::make_shared("qt_monitor")),
        queue_(4) {
    // 先把参数声明出来，再注册校验回调；初始值取自声明值。
    node_->declare_parameter<int>("status_timeout_ms", kDefaultTimeoutMs);
    status_timeout_ms_.store(node_->get_parameter("status_timeout_ms").as_int());

    // add_on_set_parameters_callback 带 RCUTILS_WARN_UNUSED：返回值必须保存，
    // 否则 handle 一析构，回调就被注销，外部 ros2 param set 不再触发校验。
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
          TelemetrySnapshot snap;
          {
            std::lock_guard<std::mutex> lock(merged_mutex_);
            merged_.stamp_ns = rclcpp::Time(msg->header.stamp, RCL_ROS_TIME).nanoseconds();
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
          TelemetrySnapshot snap;
          {
            std::lock_guard<std::mutex> lock(merged_mutex_);
            merged_.stamp_ns = rclcpp::Time(msg->header.stamp, RCL_ROS_TIME).nanoseconds();
            merged_.scan_min_range = minRange(*msg);
            merged_.scan_readings = msg->ranges.size();
            merged_.scan_online = true;
            snap = merged_;
          }
          markScanAlive();
          queue_.try_push(std::move(snap));
        });

    // KeepLast(2) + SensorDataQoS 基类 = best effort + depth 2（D1 决策表）。
    sub_image_ = node_->create_subscription<sensor_msgs::msg::Image>(
        "/image_raw", rclcpp::SensorDataQoS(rclcpp::KeepLast(2)),
        [this](const sensor_msgs::msg::Image::SharedPtr msg) {
          ImageFramePtr frame = copyImage(*msg);
          if (!frame) {
            return;  // 编码不支持或数据不完整，直接丢弃这一帧
          }
          TelemetrySnapshot snap;
          {
            std::lock_guard<std::mutex> lock(merged_mutex_);
            merged_.stamp_ns = rclcpp::Time(msg->header.stamp, RCL_ROS_TIME).nanoseconds();
            merged_.image = frame;  // 只存指针，2.76MB 不深拷第二遍
            merged_.image_online = true;
            snap = merged_;
          }
          markImageAlive();
          image_count_.fetch_add(1, std::memory_order_relaxed);
          queue_.try_push(std::move(snap));
        });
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

  // GUI 线程只写这个 atomic 请求值，不碰 node；executor 线程负责真正 set_parameter。
  void requestTimeoutMs(int v) { requested_timeout_ms_.store(v); }
  int statusTimeoutMs() const { return status_timeout_ms_.load(); }
  std::uint64_t imageCount() const { return image_count_.load(); }

  // 状态面板 QoS 列：与上面 create_subscription 传入的策略一致（D1 第 7 节决策表）。
  // 实际协商值可用 ros2 topic info -v /image_raw 另查。
  static const char* qosSummary() {
    return "/odom Reliable/10   /scan BestEffort/5   /image_raw BestEffort/2";
  }

  // 断连判据用本地到达时刻，不用 header.stamp（bag 回放时 stamp 是旧值）。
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

  void markOdomAlive() { last_odom_ms_.store(nowMs()); }
  void markScanAlive() { last_scan_ms_.store(nowMs()); }
  void markImageAlive() { last_image_ms_.store(nowMs()); }

  // 把 ROS encoding 字符串映射成 design.md 的 uint8 枚举。
  static std::uint8_t encodingCode(const std::string& enc) {
    if (enc == sensor_msgs::image_encodings::RGB8) return 0;
    if (enc == sensor_msgs::image_encodings::BGR8) return 1;
    if (enc == sensor_msgs::image_encodings::MONO8) return 2;
    return 255;
  }

  // 深拷一次到 ImageFrame：绝不把 ROS 消息内存池的裸指针跨线程交给 GUI（D1 3.1）。
  // 用 msg.step 校验行跨度，避免 padding 图像被误读成 width*3。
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
    return frame;  // shared_ptr<ImageFrame> 隐式转 shared_ptr<const ImageFrame>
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

  void spinLoop() {
    rclcpp::executors::SingleThreadedExecutor executor;
    executor.add_node(node_);
    while (running_.load() && rclcpp::ok()) {
      // GUI 的参数请求在 executor 线程落地：set_parameter 会同步触发上面的回调校验。
      const int req = requested_timeout_ms_.exchange(-1);
      if (req >= 0) {
        node_->set_parameter(rclcpp::Parameter("status_timeout_ms", req));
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

  // 必须持有 handle，否则回调被注销（RCUTILS_WARN_UNUSED）。
  rclcpp::node_interfaces::OnSetParametersCallbackHandle::SharedPtr param_handle_;
  std::atomic<int> status_timeout_ms_{kDefaultTimeoutMs};
  std::atomic<int> requested_timeout_ms_{-1};  // -1 表示无请求
  std::atomic<std::uint64_t> image_count_{0};

  std::atomic<bool> started_{false};
  std::atomic<bool> running_{false};
  std::atomic<std::int64_t> last_odom_ms_{0};
  std::atomic<std::int64_t> last_scan_ms_{0};
  std::atomic<std::int64_t> last_image_ms_{0};
  std::thread thread_;
};
