"""合成传感器数据源：同时发布 /scan /odom /image_raw。

用途：为 rosbag2 录制/回放练习提供稳定可控的三条 topic，不依赖 Gazebo。
"""
import math
import time

import rclpy
from rclpy.node import Node
from sensor_msgs.msg import LaserScan, Image
from nav_msgs.msg import Odometry


class SensorSource(Node):
    def __init__(self):
        super().__init__('sensor_source')

        # 传感器数据用 best-effort：贴近真实传感器，也演示 rosbag2 的兼容订阅
        from rclpy.qos import qos_profile_sensor_data
        self.pub_scan = self.create_publisher(LaserScan, '/scan', qos_profile_sensor_data)
        self.pub_odom = self.create_publisher(Odometry, '/odom', qos_profile_sensor_data)
        self.pub_image = self.create_publisher(Image, '/image_raw', qos_profile_sensor_data)

        self._t0 = time.monotonic()
        self._seq = 0
        # 三个不同频率，方便回放时用 hz 区分：scan 10Hz / odom 20Hz / image 5Hz
        self.create_timer(0.1, self._on_scan)
        self.create_timer(0.05, self._on_odom)
        self.create_timer(0.2, self._on_image)
        self.get_logger().info('sensor_source ready: /scan 10Hz /odom 20Hz /image_raw 5Hz')

    def _stamp(self):
        # 用节点当前 ROS 时间填 header（今天没开 use_sim_time，就是系统时间）
        return self.get_clock().now().to_msg()

    def _on_scan(self):
        msg = LaserScan()
        msg.header.stamp = self._stamp()
        msg.header.frame_id = 'base_scan'
        msg.angle_min = -math.pi
        msg.angle_max = math.pi
        msg.angle_increment = 2 * math.pi / 360
        msg.range_min = 0.12
        msg.range_max = 3.5
        # 一圈 360 个距离值，前 30 个放一个"障碍"，其余是常数
        msg.ranges = [1.5] * 360
        for i in range(30):
            msg.ranges[i] = 0.8
        self.pub_scan.publish(msg)

    def _on_odom(self):
        msg = Odometry()
        msg.header.stamp = self._stamp()
        msg.header.frame_id = 'odom'
        msg.child_frame_id = 'base_footprint'
        t = time.monotonic() - self._t0
        msg.pose.pose.position.x = 0.1 * t          # 匀速前进，方便看出位姿变化
        msg.twist.twist.linear.x = 0.1
        self.pub_odom.publish(msg)

    def _on_image(self):
        msg = Image()
        msg.header.stamp = self._stamp()
        msg.header.frame_id = 'camera_optical_frame'
        msg.height = 48
        msg.width = 64
        msg.encoding = 'rgb8'
        msg.is_bigendian = 0
        msg.step = msg.width * 3                    # rgb8 每行字节数 = width * 3
        # 64x48 全黑图，足够用于录制；data 长度必须 = step * height
        msg.data = bytes(msg.step * msg.height)
        self._seq += 1
        self.pub_image.publish(msg)


def main():
    rclpy.init()
    node = SensorSource()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        # SIGINT 时 spin 内部可能已 shutdown，先判断（D3 的坑）
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()