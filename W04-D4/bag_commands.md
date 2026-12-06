# W04-D4 可复现 bag 命令

## 终端 A：数据源（录制时开；4.5 回放前 Ctrl+C 停掉；4.6 再录时重新起）
source /opt/ros/humble/setup.bash
cd ~/yyx/W04-D4 && source install/setup.bash
ros2 run bag_source sensor_source

## 终端 C：录制 sqlite3（新开；录 10~15 秒后在此终端按 Ctrl+C 停录制）
source /opt/ros/humble/setup.bash
cd ~/yyx/W04-D4
ros2 bag record -s sqlite3 -o bags/w04_d4_demo /scan /odom /image_raw

## 终端 C（录制停掉后，同一终端）：检查 bag
source /opt/ros/humble/setup.bash
cd ~/yyx/W04-D4
ros2 bag info bags/w04_d4_demo

## 终端 D：带时钟回放（先确认终端 A 已停，ros2 topic info /scan 显示 Publisher count: 1）
source /opt/ros/humble/setup.bash
cd ~/yyx/W04-D4
ros2 bag play --clock 40 bags/w04_d4_demo

## 终端 E：测回放速率
source /opt/ros/humble/setup.bash
ros2 topic hz /scan --wall-time -w 20

## 终端 F：MCAP 再录一次（先确认终端 A 数据源还在跑）
source /opt/ros/humble/setup.bash
cd ~/yyx/W04-D4
ros2 bag record -s mcap -o bags/w04_d4_mcap /scan /odom /image_raw