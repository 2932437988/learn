#include <chrono>
#include <cstdint>

#include <rclcpp/rclcpp.hpp>

#include "sync_demo/sync_pair.hpp"

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);

  auto node = rclcpp::Node::make_shared("exact_sync");
  int64_t paired = 0;
  int64_t received_image = 0;
  int64_t received_scan = 0;

  sync_demo::PairSynchronizer<sync_demo::ExactPolicy> sync(
    node, "/camera/image", "/lidar/scan", 10);

  // ExactTime 的 stamp 取自各自 header.stamp，必须完全相等才进回调
  sync.registerCallback(
    [&](const sync_demo::ImageConstPtr & img, const sync_demo::ScanConstPtr & scan) {
      (void)img;
      (void)scan;
      ++paired;
      RCLCPP_INFO_THROTTLE(
        node->get_logger(), *node->get_clock(), 1000,
        "EXACT paired=%ld", paired);
    });

  // 单独数两路收包：用来区分「没收到数据」和「收到了但对不上」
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
        "received image=%ld scan=%ld, EXACT paired=%ld",
        received_image, received_scan, paired);
    });

  RCLCPP_INFO(node->get_logger(), "exact_sync ready: topic /camera/image + /lidar/scan");
  rclcpp::spin(node);
  rclcpp::shutdown();
  return 0;
}
