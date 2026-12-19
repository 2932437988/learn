#!/usr/bin/env python3
"""测试源：100Hz /odom（reliable）+ 10Hz /scan（sensor data），验证限流与断连告警。"""

import math
import rclpy
from rclpy.node import Node
from rclpy.qos import qos_profile_sensor_data
from nav_msgs.msg import Odometry
from sensor_msgs.msg import LaserScan


class SensorSource(Node):
    def __init__(self):
        super().__init__("sensor_source")
        # /odom 是状态量：reliable，深度 10（与上位机订阅端 QoS 匹配）
        self.odom_pub = self.create_publisher(Odometry, "/odom", 10)
        # /scan 是传感器流：best effort（与 SensorDataQoS 订阅端匹配）
        self.scan_pub = self.create_publisher(
            LaserScan, "/scan", qos_profile_sensor_data
        )
        self.t = 0.0
        # 100Hz odom -> 每 10ms
        self.odom_timer = self.create_timer(0.01, self.tick_odom)
        # 10Hz scan -> 每 100ms
        self.scan_timer = self.create_timer(0.1, self.tick_scan)

    def tick_odom(self):
        self.t += 0.01
        msg = Odometry()
        msg.header.stamp = self.get_clock().now().to_msg()
        msg.header.frame_id = "odom"
        msg.pose.pose.position.x = 0.2 * self.t
        msg.pose.pose.position.y = 0.5 * math.sin(self.t)
        msg.twist.twist.linear.x = 0.2
        self.odom_pub.publish(msg)

    def tick_scan(self):
        msg = LaserScan()
        msg.header.stamp = self.get_clock().now().to_msg()
        msg.header.frame_id = "base_scan"
        msg.angle_min = -math.pi / 2.0
        msg.angle_max = math.pi / 2.0
        msg.angle_increment = math.pi / 180.0
        msg.range_min = 0.05
        msg.range_max = 10.0
        # 最近距离随时间在 0.5~2.5m 波动，曲线会动，便于截图证据
        nearest = 1.5 + 1.0 * math.sin(self.t * 0.5)
        msg.ranges = [max(msg.range_min, min(msg.range_max, nearest + 0.01 * i))
                      for i in range(181)]
        self.scan_pub.publish(msg)


def main(args=None):
    rclpy.init(args=args)
    node = SensorSource()
    # rclpy 节点启动不会自动打印横幅，显式 print 一行便于确认脚本已起来
    print("[sensor_source] started: /odom 100Hz reliable, /scan 10Hz best effort", flush=True)
    try:
        rclpy.spin(node)
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == "__main__":
    main()
