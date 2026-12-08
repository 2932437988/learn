from launch import LaunchDescription
from launch_ros.actions import Node


def generate_launch_description():
    # 偏移不在启动时传，统一用 ros2 param set 在运行中改：
    #   ros2 param set /companion_source offset_ms 20
    # companion_source 每次 tick 都读取该参数，改完立即生效。
    return LaunchDescription([
        Node(
            package='sync_demo',
            executable='companion_source.py',
            name='companion_source',
        ),
        Node(
            package='sync_demo',
            executable='exact_sync',
            name='exact_sync',
        ),
        Node(
            package='sync_demo',
            executable='approx_sync',
            name='approx_sync',
        ),
    ])
