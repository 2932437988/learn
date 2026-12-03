from launch import LaunchDescription
from launch_ros.actions import Node


def generate_launch_description():
    return LaunchDescription([
        Node(
            package='tf2_lab',
            executable='static_tf2_broadcaster',
            name='static_tf2_broadcaster',
            output='screen',
        ),
        Node(
            package='tf2_lab',
            executable='dynamic_tf2_broadcaster',
            name='dynamic_tf2_broadcaster',
            output='screen',
        ),
        Node(
            package='tf2_lab',
            executable='tf2_listener',
            name='tf2_listener',
            output='screen',
        ),
    ])