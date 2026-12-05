#!/usr/bin/env python3
"""记录 Gazebo 仿真时间与真实时间的差异。

用法（不要传 use_sim_time:=true，原因见教程 3.3）：
  ros2 run sim_time_probe clock_probe

脚本自己写 ~/yyx/W04-D3/clock_probe_log.csv，不用 tee 管道——
Ctrl+C 时 tee 先退出会让 ros2 的 stdout 变成断管，报 BrokenPipeError 噪音。
"""
import os
import time

import rclpy
from rclpy.node import Node
from rclpy.qos import QoSProfile, ReliabilityPolicy
from rosgraph_msgs.msg import Clock

LOG_PATH = os.path.expanduser('~/yyx/W04-D3/clock_probe_log.csv')


class ClockProbe(Node):
    def __init__(self):
        super().__init__('clock_probe')
        # 真实时间基准用 monotonic，不受系统时间跳变影响
        self._wall_t0 = time.monotonic()
        self._sim_t0 = None
        self._sim_now = None
        # /clock 发布端用 rclcpp::ClockQoS()：KeepLast(1) + BestEffort + Volatile。
        # 订阅端必须也是 BestEffort；默认的 Reliable 订阅与 BestEffort 发布不兼容，
        # 会打印 "incompatible QoS ... RELIABILITY" 且一条都收不到。
        clock_qos = QoSProfile(depth=1, reliability=ReliabilityPolicy.BEST_EFFORT)
        self.create_subscription(Clock, '/clock', self._on_clock, clock_qos)
        self.create_timer(1.0, self._report)
        self._log = open(LOG_PATH, 'w', encoding='utf-8')
        self._log.write('wall_s,sim_s,delta_s\n')
        self._log.flush()
        print('logging to', LOG_PATH, flush=True)

    def _on_clock(self, msg):
        self._sim_now = msg.clock.sec + msg.clock.nanosec * 1e-9
        self._frames = getattr(self, '_frames', 0) + 1

    def _report(self):
        wall = time.monotonic() - self._wall_t0
        if self._sim_now is None:
            self.get_logger().warn('waiting for /clock ...')
            return
        if self._sim_t0 is None:
            self._sim_t0 = self._sim_now
        sim = self._sim_now - self._sim_t0
        line = '%.3f,%.3f,%+.3f\n' % (wall, sim, wall - sim)
        self._log.write(line)
        self._log.flush()
        print(line, end='', flush=True)


def main():
    rclpy.init()
    node = ClockProbe()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node._log.close()
        node.destroy_node()
        # SIGINT 时 spin 内部已经 shutdown 过 context，无条件再调会报
        # "rcl_shutdown already called on the given context"。先判断再调。
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()