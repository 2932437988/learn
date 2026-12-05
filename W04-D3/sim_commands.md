终端 A（启动世界）：
source /opt/ros/humble/setup.bash
export TURTLEBOT3_MODEL=waffle_pi
export SVGA_VGPU10=0
ros2 launch turtlebot3_gazebo turtlebot3_world.launch.py
VMware 里 GUI 崩溃时，上面再加一行 export LIBGL_ALWAYS_SOFTWARE=1。
终端 B（验证 topic）：
source /opt/ros/humble/setup.bash
ros2 topic hz /scan
ros2 topic hz /odom
ros2 topic hz /clock
终端 C（驱动小车）：
source /opt/ros/humble/setup.bash
ros2 topic pub -r 10 /cmd_vel geometry_msgs/msg/Twist "{linear: {x: 0.15}, angular: {z: 0.0}}"
终端 D（记录时间差）：
cd ~/yyx/W04-D3
source install/setup.bash
ros2 run sim_time_probe clock_probe