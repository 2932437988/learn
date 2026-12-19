#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/string.hpp"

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

// 纯 C++ 类，刻意不继承 QObject（W05-D1 design.md 第 6 节）：
// 它活在 executor 线程，只通过队列把数据交给 GUI 线程。
class RosBridge {
 public:
  RosBridge()
      : node_(rclcpp::Node::make_shared("qt_monitor")),
        queue_(4) {
    sub_ = node_->create_subscription<std_msgs::msg::String>(
        "/chatter", 10,
        [this](const std_msgs::msg::String::SharedPtr msg) {
          queue_.try_push(msg->data);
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

  bool take(std::string& out) { return queue_.try_pop(out); }
  std::uint64_t dropped() const { return queue_.dropped(); }

 private:
  void spinLoop() {
    rclcpp::executors::SingleThreadedExecutor executor;
    executor.add_node(node_);
    while (running_.load() && rclcpp::ok()) {
      // spin_some 有界返回，让 stop() 能在 100ms 内 join 线程；
      // 这是 design.md 第 5 节关停顺序的落地，不走全局 rclcpp::shutdown。
      executor.spin_some(std::chrono::milliseconds(100));
    }
  }

  rclcpp::Node::SharedPtr node_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr sub_;
  LatestValueQueue<std::string> queue_;
  std::atomic<bool> started_{false};
  std::atomic<bool> running_{false};
  std::thread thread_;
};
