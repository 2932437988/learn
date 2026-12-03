#include <chrono>
#include <functional>
#include <memory>

#include "geometry_msgs/msg/transform_stamped.hpp"
#include "rclcpp/rclcpp.hpp"
#include "tf2/exceptions.h"
#include "tf2/time.h"
#include "tf2_ros/buffer.h"
#include "tf2_ros/transform_listener.h"

class TF2Listener : public rclcpp::Node
{
public:
  TF2Listener()
  : Node("tf2_listener")
  {
    // 第一参数必须是 clock；第二参数 cache_time 用默认（10 秒）
    tf_buffer_ = std::make_shared<tf2_ros::Buffer>(this->get_clock());
    // spin_thread=true（默认）：内部起独立线程订阅 /tf 和 /tf_static，
    // 并 setUsingDedicatedThread(true)，这样带 timeout 的查询才不会必超时
    tf_listener_ = std::make_shared<tf2_ros::TransformListener>(*tf_buffer_, this);

    timer_ = this->create_wall_timer(
      std::chrono::milliseconds(500),
      std::bind(&TF2Listener::lookup_timer_callback, this));
  }

private:
  void lookup_timer_callback()
  {
    try {
      // TimePointZero = 取缓冲区里最新的那一帧，不指定具体时刻
      auto transform = tf_buffer_->lookupTransform(
        "map", "base_footprint", tf2::TimePointZero);
      RCLCPP_INFO(
        this->get_logger(),
        "base_footprint in map: x=%.2f y=%.2f z=%.2f",
        transform.transform.translation.x,
        transform.transform.translation.y,
        transform.transform.translation.z);
    } catch (const tf2::TransformException & ex) {
      RCLCPP_WARN(this->get_logger(), "could not transform: %s", ex.what());
    }
  }

  std::shared_ptr<tf2_ros::Buffer> tf_buffer_;
  std::shared_ptr<tf2_ros::TransformListener> tf_listener_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<TF2Listener>());
  rclcpp::shutdown();
  return 0;
}