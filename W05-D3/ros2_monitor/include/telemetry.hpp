#pragma once

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "rclcpp/rclcpp.hpp"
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

// D1 design.md 第 3.2 节的 TelemetrySnapshot：D3 只用到 odom 与 scan 摘要字段，
// 图像相关字段（ImageFramePtr）留到 W05-D4 接入 /image_raw 时再加。
struct TelemetrySnapshot {
  std::int64_t stamp_ns{0};       // 采样时刻（消息 header.stamp）
  double odom_x{0.0};
  double odom_y{0.0};
  double odom_yaw{0.0};
  double vel_x{0.0};
  double vel_yaw{0.0};
  float scan_min_range{0.0F};
  std::size_t scan_readings{0};
  bool odom_online{false};
  bool scan_online{false};
  std::uint64_t dropped_frames{0};
};

// 纯 C++ 桥接类，不继承 QObject（同 D2）。两路订阅按 D1 第 7 节 QoS 决策表：
// /odom 是状态量用 reliable；/scan 是传感器流用 best effort（SensorDataQoS）。
class RosBridge {
 public:
  RosBridge()
      : node_(rclcpp::Node::make_shared("qt_monitor")),
        queue_(4) {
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
            snap = merged_;  // 推完整快照：保留另一路字段，避免曲线画到 0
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
            snap = merged_;  // 推完整快照：保留另一路字段
          }
          markScanAlive();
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

  // 断连判据用「本地到达时刻」，不用 header.stamp：
  // bag 回放时 stamp 是录制时的旧值，用它判超时会永远告警。
  bool odomAlive(std::chrono::milliseconds timeout) const {
    return alive(last_odom_ms_.load(), timeout);
  }
  bool scanAlive(std::chrono::milliseconds timeout) const {
    return alive(last_scan_ms_.load(), timeout);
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

  // 跳过 NaN / inf / 超出 [range_min, range_max] 的无效点，避免把 inf 画进曲线。
  static float minRange(const sensor_msgs::msg::LaserScan& scan) {
    float best = scan.range_max > 0.0F ? scan.range_max : 100.0F;
    bool found = false;
    for (float r : scan.ranges) {
      if (!std::isfinite(r)) {
        continue;
      }
      if (r < scan.range_min || r > scan.range_max) {
        continue;
      }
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
      executor.spin_some(std::chrono::milliseconds(100));
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr sub_odom_;
  rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr sub_scan_;
  LatestValueQueue<TelemetrySnapshot> queue_;
  // 两路回调各自只更新自己字段，合并到同一份快照再入队。
  // 否则 GUI 取到的快照另一路字段是 0，曲线会在真值和 0 之间高频震荡。
  TelemetrySnapshot merged_;
  std::mutex merged_mutex_;
  std::atomic<bool> started_{false};
  std::atomic<bool> running_{false};
  std::atomic<std::int64_t> last_odom_ms_{0};
  std::atomic<std::int64_t> last_scan_ms_{0};
  std::thread thread_;
};
