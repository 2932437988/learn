#include <chrono>
#include <functional>
#include <memory>

#include "geometry_msgs/msg/transform_stamped.hpp"
#include "rclcpp/rclcpp.hpp"
#include "tf2_ros/transform_broadcaster.h"

class DynamicTF2Broadcaster : public rclcpp::Node
{
public:
  DynamicTF2Broadcaster()
  : Node("dynamic_tf2_broadcaster"), count_(0)
  {
    broadcaster_ = std::make_shared<tf2_ros::TransformBroadcaster>(this);
    timer_ = this->create_wall_timer(
      std::chrono::milliseconds(100),
      std::bind(&DynamicTF2Broadcaster::broadcast_timer_callback, this));
    RCLCPP_INFO(this->get_logger(), "broadcast dynamic transform: odom -> base_footprint at 10 Hz");
  }

private:
  void broadcast_timer_callback()
  {
    geometry_msgs::msg::TransformStamped t;
    t.header.stamp = this->get_clock()->now();
    t.header.frame_id = "odom";              // 父坐标系
    t.child_frame_id = "base_footprint";     // 子坐标系
    // 让 base_footprint 沿 x 轴每周期前进 1 cm，模拟机器人匀速运动
    t.transform.translation.x = count_ * 0.01;
    t.transform.translation.y = 0.0;
    t.transform.translation.z = 0.0;
    t.transform.rotation.x = 0.0;            // 单位四元数：不转向
    t.transform.rotation.y = 0.0;
    t.transform.rotation.z = 0.0;
    t.transform.rotation.w = 1.0;

    broadcaster_->sendTransform(t);
    count_++;
  }

  std::shared_ptr<tf2_ros::TransformBroadcaster> broadcaster_;
  rclcpp::TimerBase::SharedPtr timer_;
  int count_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<DynamicTF2Broadcaster>());
  rclcpp::shutdown();
  return 0;
}