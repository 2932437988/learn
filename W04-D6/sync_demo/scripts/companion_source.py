#!/usr/bin/env python3
"""相机 + 雷达合成源，给 message_filters 时间同步练习用。

两路共用同一个采样时刻 base，保证 offset_ms=0 时两路 header.stamp 完全相等，
ExactTime 能配上；offset_ms 通过 ROS 参数动态给雷达 stamp 加偏移。

QoS 用默认的 reliable（depth 10），与 message_filters::Subscriber 的默认 QoS 一致。
注意：D4 的 sensor_source.py 用的是 best-effort，本节点不能复用它——
QoS 不兼容会让同步节点一条都收不到。
"""
import math

import rclpy
from rclpy.duration import Duration
from rclpy.node import Node
from sensor_msgs.msg import Image, LaserScan


class CompanionSource(Node):
    def __init__(self):
        super().__init__('companion_source')
        self.declare_parameter('offset_ms', 0)

        # reliable QoS（默认），depth 10；与 message_filters::Subscriber 默认一致
        self.pub_image = self.create_publisher(Image, '/camera/image', 10)
        self.pub_scan = self.create_publisher(LaserScan, '/lidar/scan', 10)

        self.create_timer(0.1, self._tick)  # 两路同频 10 Hz
        self.get_logger().info('companion_source ready: /camera/image + /lidar/scan @10Hz')

    def _tick(self):
        offset_ms = int(self.get_parameter('offset_ms').value)
        base = self.get_clock().now()  # rclpy.time.Time，两路共用

        img = Image()
        img.header.stamp = base.to_msg()
        img.header.frame_id = 'camera_optical_frame'
        img.height = 48
        img.width = 64
        img.encoding = 'rgb8'
        img.is_bigendian = 0
        img.step = img.width * 3
        img.data = bytes(img.step * img.height)

        scan = LaserScan()
        # 人为偏移只加在雷达这一路，制造两路 stamp 不一致
        scan.header.stamp = (base + Duration(nanoseconds=offset_ms * 1_000_000)).to_msg()
        scan.header.frame_id = 'base_scan'
        scan.angle_min = -math.pi
        scan.angle_max = math.pi
        scan.angle_increment = 2 * math.pi / 360
        scan.range_min = 0.12
        scan.range_max = 3.5
        scan.ranges = [1.5] * 360
        for i in range(30):
            scan.ranges[i] = 0.8
        scan.intensities = []

        self.pub_image.publish(img)
        self.pub_scan.publish(scan)


def main(args=None):
    rclpy.init(args=args)
    node = CompanionSource()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()
