#!/usr/bin/env python3
"""W06-D1 录制用数据源：从 W05-D6/load_source.py 拷贝，仅改 main() 的退出处理。

W05-D6 版用 kill 停进程时，rclpy 的 SIGTERM handler 会先 shutdown context，
spin 抛 ExternalShutdownException；原版只捕获 KeyboardInterrupt，于是打印一大段
traceback，随后 finally 里的 rclpy.shutdown() 又报 "rcl_shutdown already called"。
bag 本身录得好好的，但日志看着像失败。这里按 rclpy 官方异常类捕获，并加
rclpy.ok() 守卫，日志干净。其余发布逻辑与 D6 完全一致，一个字节没改。

运行：
  source /opt/ros/humble/setup.bash
  python3 ~/yyx/W06-D1/load_source.py

判据：另开终端 ros2 topic hz /odom 显示约 100Hz，/scan 约 10Hz，/image_raw 约 30Hz。
"""
import math
import time

import rclpy
from rclpy.executors import ExternalShutdownException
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
    except (KeyboardInterrupt, ExternalShutdownException):
        # build_and_run.sh 用 kill 停数据源：SIGTERM 触发 rclpy 自行 shutdown，
        # spin 以 ExternalShutdownException 退出，属正常收尾，不打 traceback。
        pass
    finally:
        node.destroy_node()
        # SIGTERM 路径里 context 可能已经 shutdown，重复调用会报 RCLError。
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()
