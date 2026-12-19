#!/usr/bin/env python3
"""现场问题数据源：正常发 /odom /scan /image_raw，但在 12~15 秒注入定位跳变。

配合 W05-D5 演练：录 bag -> 回放 -> 用暂停/单步/跳转定位故障时刻。
故障设定：t ∈ [12, 15) 秒时 odom_x 突然 +5.0 m（模拟定位丢失/跳变），
          scan 最近距离骤降到 0.2 m（模拟误检障碍物）。15 秒后自动恢复。
这样 bag 里有一段"可复现的现场问题"，回放时靠 GUI 的 seek 精确定位。
"""

import math
import rclpy
from rclpy.node import Node
from rclpy.qos import qos_profile_sensor_data
from nav_msgs.msg import Odometry
from sensor_msgs.msg import LaserScan
from sensor_msgs.msg import Image
from std_msgs.msg import Header

WIDTH = 160
HEIGHT = 120
FAULT_START = 12.0
FAULT_END = 15.0


class IncidentSource(Node):
    def __init__(self):
        super().__init__("incident_source")
        self.odom_pub = self.create_publisher(Odometry, "/odom", 10)
        self.scan_pub = self.create_publisher(LaserScan, "/scan", qos_profile_sensor_data)
        self.image_pub = self.create_publisher(
            Image, "/image_raw", qos_profile_sensor_data
        )
        self.t = 0.0
        self.fault_logged = False
        # 背景预计算一次，逐帧只切片覆盖竖条，避免逐像素循环拖慢帧率
        self.background = bytes(
            bytearray(
                [
                    (x * 255 // WIDTH + y * 60 // HEIGHT) % 256
                    for y in range(HEIGHT)
                    for x in range(WIDTH)
                    for _ in range(3)
                ]
            )
        )
        self.create_timer(0.01, self.tick_odom)
        self.create_timer(0.1, self.tick_scan)
        self.create_timer(1.0 / 30.0, self.tick_image)

    def in_fault(self):
        return FAULT_START <= self.t < FAULT_END

    def tick_odom(self):
        self.t += 0.01
        in_fault = self.in_fault()
        if in_fault and not self.fault_logged:
            print(f"[incident_source] FAULT injected at t={self.t:.2f}s: "
                  "odom_x += 5.0 m, scan_min -> 0.2 m", flush=True)
            self.fault_logged = True
        if not in_fault and self.fault_logged and self.t >= FAULT_END:
            print(f"[incident_source] recovered at t={self.t:.2f}s", flush=True)
            self.fault_logged = False
        x = 0.2 * self.t + (5.0 if in_fault else 0.0)
        msg = Odometry()
        msg.header.stamp = self.get_clock().now().to_msg()
        msg.header.frame_id = "odom"
        msg.pose.pose.position.x = x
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
        nearest = 0.2 if self.in_fault() else 1.5 + 1.0 * math.sin(self.t * 0.5)
        msg.ranges = [max(msg.range_min, min(msg.range_max, nearest + 0.01 * i))
                      for i in range(181)]
        self.scan_pub.publish(msg)

    def tick_image(self):
        bar_x = int((self.t * 40) % (WIDTH - 20))
        data = bytearray(self.background)
        for y in range(HEIGHT):
            row = y * WIDTH * 3
            for x in range(bar_x, min(bar_x + 20, WIDTH)):
                p = row + x * 3
                data[p] = 255
                data[p + 1] = 255
                data[p + 2] = 255
        msg = Image()
        msg.header = Header()
        msg.header.stamp = self.get_clock().now().to_msg()
        msg.header.frame_id = "camera"
        msg.height = HEIGHT
        msg.width = WIDTH
        msg.encoding = "rgb8"
        msg.is_bigendian = 0
        msg.step = WIDTH * 3
        msg.data = bytes(data)
        self.image_pub.publish(msg)


def main(args=None):
    rclpy.init(args=args)
    node = IncidentSource()
    print("[incident_source] started: /odom 100Hz, /scan 10Hz, "
          f"/image_raw 30Hz; FAULT at {FAULT_START}-{FAULT_END}s", flush=True)
    try:
        rclpy.spin(node)
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == "__main__":
    main()
