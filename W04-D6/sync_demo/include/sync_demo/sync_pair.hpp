#pragma once

// 阶段 3 融合跟踪可复用模块：把「相机 + 雷达」两路订阅和同步策略封成一个模板类。
// 换策略只需换模板参数 ExactPolicy / ApproxPolicy，订阅与回调骨架不变。

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <rclcpp/rclcpp.hpp>
#include <rmw/qos_profiles.h>
#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>

#include <message_filters/subscriber.h>
#include <message_filters/sync_policies/approximate_time.h>
#include <message_filters/sync_policies/exact_time.h>
#include <message_filters/synchronizer.h>

namespace sync_demo
{

using Image = sensor_msgs::msg::Image;
using Scan = sensor_msgs::msg::LaserScan;
using ImageConstPtr = Image::ConstSharedPtr;
using ScanConstPtr = Scan::ConstSharedPtr;

using ExactPolicy = message_filters::sync_policies::ExactTime<Image, Scan>;
using ApproxPolicy = message_filters::sync_policies::ApproximateTime<Image, Scan>;

template<typename Policy>
class PairSynchronizer
{
public:
  using Sync = message_filters::Synchronizer<Policy>;

  // 成员初始化顺序必须与声明顺序一致：两个订阅器先建，同步器后建（它引用前两者）
  PairSynchronizer(
    rclcpp::Node::SharedPtr node,
    const std::string & image_topic,
    const std::string & scan_topic,
    uint32_t queue_size)
  : image_sub_(node, image_topic, rmw_qos_profile_default),
    scan_sub_(node, scan_topic, rmw_qos_profile_default),
    sync_(Policy(queue_size), image_sub_, scan_sub_)
  {
  }

  // 回调签名固定为 (ImageConstPtr, ScanConstPtr)，两种策略共用
  // 注意：必须用 std::bind 包成 2 占位符对象再注册。
  // Humble 的 Signal9::addCallback(C&) 内部会用 _1.._9 再 bind 一层；
  // 裸 lambda 只有 2 个形参，转成 9 参数 std::function 会编译失败。
  // std::bind 生成的对象会忽略多余实参，正好抵消这层包装。
  template<typename Callback>
  void registerCallback(Callback cb)
  {
    auto bound = std::bind(
      cb, std::placeholders::_1, std::placeholders::_2);
    connection_ = sync_.registerCallback(bound);
  }

private:
  message_filters::Subscriber<Image> image_sub_;
  message_filters::Subscriber<Scan> scan_sub_;
  Sync sync_;
  message_filters::Connection connection_;
};

}  // namespace sync_demo
