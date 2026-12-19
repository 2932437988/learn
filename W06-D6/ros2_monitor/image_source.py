#!/usr/bin/env python3
"""D4 测试源：30Hz /image_raw（rgb8，best effort）。

画面是随时间横向往返移动的彩色竖条 + 渐变背景，肉眼可辨「画面在动」，
避免用全黑图导致「显示失败还是本来就是黑的」无法区分（D5 踩过的坑）。
白条用三角波在两端平滑反弹，不会在右端停顿、也不会瞬移回绕。

性能要点：静态渐变背景只在启动时算一次，每帧只做一次 bytearray 拷贝 +
按行切片覆盖 20 列白条。原来逐像素三重循环（320x240=76800 次/帧）在
纯 Python 下太慢，实测只能到 ~20Hz；改成切片后能稳定跑到 30Hz。
"""

import rclpy
from rclpy.node import Node
from rclpy.qos import qos_profile_sensor_data
from sensor_msgs.msg import Image

WIDTH = 320
HEIGHT = 240
CHANNELS = 3
STEP = WIDTH * CHANNELS  # rgb8：每行 960 字节，无 padding
BAR_W = 20               # 白条宽度（像素）
SPEED = 80.0             # 白条移动速度（像素/秒）


def make_background():
    """静态渐变背景，只在启动时生成一次。"""
    buf = bytearray(STEP * HEIGHT)
    for y in range(HEIGHT):
        row = y * STEP
        g = int(255 * y / HEIGHT)
        for x in range(WIDTH):
            off = row + x * CHANNELS
            buf[off] = int(255 * x / WIDTH)      # R 随 x
            buf[off + 1] = g                     # G 随 y
            buf[off + 2] = 128                   # B 固定
    return bytes(buf)


class ImageSource(Node):
    def __init__(self):
        super().__init__("image_source")
        self.pub = self.create_publisher(Image, "/image_raw", qos_profile_sensor_data)
        self.bg = make_background()      # 预计算，绝不是每帧重算
        self.white = bytes([255, 255, 255]) * BAR_W
        self.t = 0.0
        self.timer = self.create_timer(1.0 / 30.0, self.tick)

    def tick(self):
        self.t += 1.0 / 30.0
        # 三角波往返：x 从 0 -> (WIDTH-BAR_W) -> 0 平滑来回，位置连续。
        # 旧写法 int((t*80) % WIDTH) 再 min 截断，会让白条在右端停约 0.25s，
        # 然后瞬移 300px 回左边——肉眼就是「回绕时明显卡顿」。
        travel = WIDTH - BAR_W
        phase = (self.t * SPEED) % (2 * travel)
        bar_x = int(phase) if phase < travel else int(2 * travel - phase)

        # 一次 C 层拷贝拿到背景，随后只覆盖白条区域（切片是 C 层操作）。
        frame = bytearray(self.bg)
        for y in range(HEIGHT):
            off = y * STEP + bar_x * CHANNELS
            frame[off:off + BAR_W * CHANNELS] = self.white

        msg = Image()
        msg.header.stamp = self.get_clock().now().to_msg()
        msg.header.frame_id = "camera"
        msg.height = HEIGHT
        msg.width = WIDTH
        msg.encoding = "rgb8"
        msg.is_bigendian = 0
        msg.step = STEP
        msg.data = bytes(frame)
        self.pub.publish(msg)


def main(args=None):
    rclpy.init(args=args)
    node = ImageSource()
    print("[image_source] started: /image_raw 30Hz rgb8 320x240 best effort", flush=True)
    try:
        rclpy.spin(node)
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == "__main__":
    main()
