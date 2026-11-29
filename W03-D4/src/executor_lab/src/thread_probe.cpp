#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

#include <unistd.h>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp/executors/multi_threaded_executor.hpp"
#include "rclcpp/executors/single_threaded_executor.hpp"
#include "std_msgs/msg/int32.hpp"

using namespace std::chrono_literals;

namespace {

// std::thread::id 不能用 %d 打印，转成字符串
std::string tid_string()
{
  std::stringstream ss;
  ss << std::this_thread::get_id();
  return ss.str();
}

}  // namespace

class ThreadProbe : public rclcpp::Node
{
public:
  explicit ThreadProbe(const rclcpp::NodeOptions & options)
  : rclcpp::Node("thread_probe", options)
  {
    this->declare_parameter("executor", "single");
    this->declare_parameter("threads", 2);
    this->declare_parameter("group_mode", "default");
    this->declare_parameter("slow_ms", 300);
    this->declare_parameter("work_ms", 5);

    slow_ms_ = static_cast<int>(this->get_parameter("slow_ms").as_int());
    work_ms_ = static_cast<int>(this->get_parameter("work_ms").as_int());
    const int threads = this->get_parameter("threads").as_int();
    threads_ = threads > 0 ? static_cast<std::size_t>(threads) : 1;
    const std::string mode = this->get_parameter("group_mode").as_string();

    // 关键：group 必须存成成员变量（slow_group_ / fast_group_），不能用局部变量。
    // 原因：NodeBase 的 callback_groups_ 存的是 WeakPtr，只对默认 group 持强引用；
    // TimerBase 也不持有 group。若 group 只是构造函数局部变量，函数返回即销毁，
    // executor.add_node() 遍历时 weak_ptr.lock() 全部失败，回调永远不会执行。
    if (mode == "separate") {
      // 两个互斥组：组内串行、组间并行
      slow_group_ = this->create_callback_group(
        rclcpp::CallbackGroupType::MutuallyExclusive);
      fast_group_ = this->create_callback_group(
        rclcpp::CallbackGroupType::MutuallyExclusive);
    } else if (mode == "reentrant") {
      // 同一个 Reentrant 组：组内也可并行
      slow_group_ = this->create_callback_group(
        rclcpp::CallbackGroupType::Reentrant);
      fast_group_ = slow_group_;
    } else {
      // default：两个成员保持 nullptr，create_wall_timer 会改用节点默认互斥组
    }

    slow_timer_ = this->create_wall_timer(
      1s, [this]() {this->slow_callback();}, slow_group_);
    fast_timer_ = this->create_wall_timer(
      200ms, [this]() {this->fast_callback();}, fast_group_);

    RCLCPP_INFO(get_logger(),
      "ThreadProbe ready pid=%ld executor=%s threads=%zu group_mode=%s slow_ms=%d work_ms=%d",
      static_cast<long>(getpid()),
      this->get_parameter("executor").as_string().c_str(),
      threads_, mode.c_str(), slow_ms_, work_ms_);
  }

private:
  // 模拟一个耗时回调：先打开始日志，sleep 一段时间，再打结束日志
  void slow_callback()
  {
    const int64_t begin_ns = now_ns();
    const long tid = static_cast<long>(gettid());
    RCLCPP_INFO(get_logger(),
      "[slow] tid=%s gettid=%ld seq=%ld phase=BEGIN",
      tid_string().c_str(), tid, static_cast<long>(slow_seq_.fetch_add(1) + 1));

    std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms_));

    const int64_t elapsed_ms = (now_ns() - begin_ns) / 1000000;
    RCLCPP_INFO(get_logger(),
      "[slow] tid=%s gettid=%ld seq=%ld phase=END elapsed=%ldms",
      tid_string().c_str(), tid, static_cast<long>(slow_seq_.load()),
      static_cast<long>(elapsed_ms));
  }

  // 短回调：每 200ms 一次，用来观察它被慢回调堵了多久
  void fast_callback()
  {
    const int64_t current = now_ns();
    const int64_t previous = last_fast_ns_.exchange(current);
    const int64_t gap_ms = previous == 0 ? 0 : (current - previous) / 1000000;

    std::this_thread::sleep_for(std::chrono::milliseconds(work_ms_));

    RCLCPP_INFO(get_logger(),
      "[fast] tid=%s gettid=%ld seq=%ld gap=%ldms",
      tid_string().c_str(), static_cast<long>(gettid()),
      static_cast<long>(fast_seq_.fetch_add(1) + 1), static_cast<long>(gap_ms));
  }

  static int64_t now_ns()
  {
    return static_cast<int64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  }

  rclcpp::TimerBase::SharedPtr slow_timer_;
  rclcpp::TimerBase::SharedPtr fast_timer_;
  // 必须存成成员：node 内部只持有 WeakPtr，强引用在这里，否则 group 提前销毁
  rclcpp::CallbackGroup::SharedPtr slow_group_;
  rclcpp::CallbackGroup::SharedPtr fast_group_;
  std::atomic<int64_t> slow_seq_{0};
  std::atomic<int64_t> fast_seq_{0};
  std::atomic<int64_t> last_fast_ns_{0};
  int slow_ms_ = 300;
  int work_ms_ = 5;
  std::size_t threads_ = 1;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  auto node = std::make_shared<ThreadProbe>(rclcpp::NodeOptions());

  const std::string kind = node->get_parameter("executor").as_string();
  if (kind == "multi") {
    // as_int() 返回 int64_t，负数会转成巨大 size_t，先 clamp
    const int64_t raw = node->get_parameter("threads").as_int();
    const std::size_t nthreads =
      static_cast<std::size_t>(raw > 0 ? raw : 1);
    // 构造签名见 3.2：options, number_of_threads, yield_before_execute, timeout
    rclcpp::executors::MultiThreadedExecutor executor(
      rclcpp::ExecutorOptions(), nthreads);
    RCLCPP_INFO(node->get_logger(), "executor=multi actual_threads=%zu",
      executor.get_number_of_threads());
    executor.add_node(node);
    executor.spin();
  } else {
    rclcpp::executors::SingleThreadedExecutor executor;
    RCLCPP_INFO(node->get_logger(), "executor=single actual_threads=1");
    executor.add_node(node);
    executor.spin();
  }

  rclcpp::shutdown();
  return 0;
}