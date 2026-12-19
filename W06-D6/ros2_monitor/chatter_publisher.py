#!/usr/bin/env python3
"""最小测试源：向 /chatter 发布递增字符串，验证 Qt 窗口的订阅链路。"""

import rclpy
from rclpy.node import Node
from std_msgs.msg import String


class ChatterPublisher(Node):
    def __init__(self):
        super().__init__("chatter_publisher")
        self.publisher_ = self.create_publisher(String, "/chatter", 10)
        self.count = 0
        self.timer = self.create_timer(0.2, self.tick)  # 5 Hz

    def tick(self):
        msg = String()
        msg.data = "hello #{}".format(self.count)
        self.publisher_.publish(msg)
        self.get_logger().info("publish: {}".format(msg.data))
        self.count += 1


def main(args=None):
    rclpy.init(args=args)
    node = ChatterPublisher()
    try:
        rclpy.spin(node)
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == "__main__":
    main()
