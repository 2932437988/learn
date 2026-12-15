#!/usr/bin/env python3
"""W05-D6 100Hz 压测数据源：odom 100Hz + scan 10Hz + image 30Hz。

用途：代替 D5 的 incident_source.py 持续发三路数据，配合 perf/top 量 CPU。
不做故障注入（纯负载），故障定位仍是 D5 的事。

运行：
  source /opt/ros/humble/setup.bash
  python3 ~/yyx/W05-D6/load_source.py

判据：另开终端 ros2 topic hz /odom 显示约 100Hz，/scan 约 10Hz，/image_raw 约 30Hz。
"""
import math
import time

import rclpy
from rclpy.node import Node
from nav_msgs.msg import Odometry
from sensor_msgs.msg import LaserScan, Image


class LoadSource(Node):
    def __init__(self):
        super().__init__('d6_load_source')
        self.pub_odom = self.create_publisher(Odometry, '/odom', 10)
        self.pub_scan = self.create_publisher(LaserScan, '/scan', 10)
        self.pub_image = self.create_publisher(Image, '/image_raw', 10)
        self.t0 = time.monotonic()
        self.create_timer(1.0 / 100.0, self.tick_odom)
        self.create_timer(1.0 / 10.0, self.tick_scan)
        self.create_timer(1.0 / 30.0, self.tick_image)
        self.n_odom = 0
        self.get_logger().info('load source: odom 100Hz / scan 10Hz / image 30Hz')

    def _stamp(self):
        now = self.get_clock().now()
        return now.to_msg()

    def tick_odom(self):
        t = time.monotonic() - self.t0
        msg = Odometry()
        msg.header.stamp = self._stamp()
        msg.header.frame_id = 'odom'
        msg.pose.pose.position.x = 2.0 + t * 0.05
        msg.pose.pose.position.y = math.sin(t * 0.5) * 0.3
        msg.twist.twist.linear.x = 0.05
        self.pub_odom.publish(msg)
        self.n_odom += 1

    def tick_scan(self):
        t = time.monotonic() - self.t0
        msg = LaserScan()
        msg.header.stamp = self._stamp()
        msg.header.frame_id = 'laser'
        msg.angle_min = -math.pi
        msg.angle_max = math.pi
        msg.angle_increment = math.pi / 180.0
        msg.range_min = 0.05
        msg.range_max = 10.0
        msg.ranges = [1.5 + 0.2 * math.sin(t + i * 0.01) for i in range(360)]
        self.pub_scan.publish(msg)

    def tick_image(self):
        t = time.monotonic() - self.t0
        w, h = 160, 120
        msg = Image()
        msg.header.stamp = self._stamp()
        msg.height = h
        msg.width = w
        msg.encoding = 'mono8'
        msg.is_bigendian = 0
        msg.step = w
        bar_x = int((t * 60.0) % w)
        row = bytearray(w)
        for x in range(w):
            row[x] = 255 if abs(x - bar_x) < 6 else 40
        msg.data = bytes(row) * h
        self.pub_image.publish(msg)


def main():
    rclpy.init()
    node = LoadSource()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == '__main__':
    main()
