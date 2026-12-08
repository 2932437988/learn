#include <chrono>
#include <cstdint>

#include <rclcpp/rclcpp.hpp>

#include "sync_demo/sync_pair.hpp"

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);

  auto node = rclcpp::Node::make_shared("approx_sync");
  int64_t paired = 0;
  int64_t received_image = 0;
  int64_t received_scan = 0;

  sync_demo::PairSynchronizer<sync_demo::ApproxPolicy> sync(
    node, "/camera/image", "/lidar/scan", 10);

  // ApproximateTime 用队列里时间戳最接近的一对，不强求 stamp 完全相等
  sync.registerCallback(
    [&](const sync_demo::ImageConstPtr & img, const sync_demo::ScanConstPtr & scan) {
      const auto image_ns = rclcpp::Time(img->header.stamp, RCL_ROS_TIME).nanoseconds();
      const auto scan_ns = rclcpp::Time(scan->header.stamp, RCL_ROS_TIME).nanoseconds();
      const double dt_ms = static_cast<double>(scan_ns - image_ns) / 1e6;
      ++paired;
      RCLCPP_INFO_THROTTLE(
        node->get_logger(), *node->get_clock(), 1000,
        "APPROX paired=%ld dt_ms=%.3f", paired, dt_ms);
    });

  auto sub_image = node->create_subscription<sync_demo::Image>(
    "/camera/image", 10,
    [&](const sync_demo::ImageConstPtr &) {++received_image;});
  auto sub_scan = node->create_subscription<sync_demo::Scan>(
    "/lidar/scan", 10,
    [&](const sync_demo::ScanConstPtr &) {++received_scan;});
  (void)sub_image;
  (void)sub_scan;

  auto timer = node->create_wall_timer(
    std::chrono::seconds(2),
    [&]() {
      RCLCPP_INFO(
        node->get_logger(),
        "received image=%ld scan=%ld, APPROX paired=%ld",
        received_image, received_scan, paired);
    });

  RCLCPP_INFO(node->get_logger(), "approx_sync ready: topic /camera/image + /lidar/scan");
  rclcpp::spin(node);
  rclcpp::shutdown();
  return 0;
}
