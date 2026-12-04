import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch_ros.actions import Node


def generate_launch_description():
    pkg_share = get_package_share_directory('robot_urdf')
    urdf_file = os.path.join(pkg_share, 'urdf', 'robot.urdf')
    rviz_cfg = os.path.join(pkg_share, 'rviz', 'robot.rviz')

    with open(urdf_file, 'r', encoding='utf-8') as infp:
        robot_desc = infp.read()

    # rsp: 必须拿到 robot_description 参数，否则启动即退出
    robot_state_publisher = Node(
        package='robot_state_publisher',
        executable='robot_state_publisher',
        name='robot_state_publisher',
        output='screen',
        parameters=[{'robot_description': robot_desc}],
    )

    # jsp: URDF 用命令行位置参数传入，不依赖 topic 到达顺序
    joint_state_publisher = Node(
        package='joint_state_publisher',
        executable='joint_state_publisher',
        name='joint_state_publisher',
        output='screen',
        arguments=[urdf_file],
    )

    rviz = Node(
        package='rviz2',
        executable='rviz2',
        name='rviz2',
        arguments=['-d', rviz_cfg],
        output='screen',
    )

    return LaunchDescription([
        robot_state_publisher,
        joint_state_publisher,
        rviz,
    ])