#include <memory>

#include "geometry_msgs/msg/transform_stamped.hpp"
#include "rclcpp/rclcpp.hpp"
#include "tf2_ros/static_transform_broadcaster.h"

class StaticTF2Broadcaster : public rclcpp::Node
{
public:
  StaticTF2Broadcaster()
  : Node("static_tf2_broadcaster")
  {
    // map -> odom：世界坐标系关系，教学上按静态处理，只广播一次
    geometry_msgs::msg::TransformStamped t;
    t.header.stamp = this->get_clock()->now();
    t.header.frame_id = "map";         // 父坐标系
    t.child_frame_id = "odom";         // 子坐标系
    t.transform.translation.x = 1.0;   // odom 原点在 map 里 x 方向偏 1 米
    t.transform.translation.y = 2.0;   // y 方向偏 2 米
    t.transform.translation.z = 0.0;
    t.transform.rotation.x = 0.0;      // 单位四元数：不旋转
    t.transform.rotation.y = 0.0;
    t.transform.rotation.z = 0.0;
    t.transform.rotation.w = 1.0;

    // 用成员 shared_ptr 持有，保证 publisher 生命周期覆盖整个节点
    broadcaster_ = std::make_shared<tf2_ros::StaticTransformBroadcaster>(this);
    broadcaster_->sendTransform(t);
    RCLCPP_INFO(this->get_logger(), "broadcast static transform: map -> odom");
  }

private:
  std::shared_ptr<tf2_ros::StaticTransformBroadcaster> broadcaster_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<StaticTF2Broadcaster>());
  rclcpp::shutdown();
  return 0;
}