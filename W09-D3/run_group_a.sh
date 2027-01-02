#!/usr/bin/env bash
# W09-D3 组 A 一键 5 轮采集：ROS 2 默认 DDS + sensor_msgs/msg/Image，serialization=on
# 口径：W09-D1 protocol.md v1.1 §3.1（warmup=500 / frames=10000 / 5 轮）
# 原始 csv、meta、env.txt、summary.csv 全部保存在 ~/yyx/W09-D1/bench/A/on/
set -euo pipefail

cd ~/yyx/W09-D3
# ROS 2 Humble 的 setup.bash 引用未绑定的 AMENT_TRACE_SETUP_FILES（ament/ament_package#148），
# 与 set -u 冲突；只在 source 期间临时关 -u，保留 -e 与 pipefail。
set +u
# shellcheck disable=SC1091
source /opt/ros/humble/setup.bash
set -u
colcon build --packages-select dds_bench
set +u
# shellcheck disable=SC1091
source install/setup.bash
set -u

out="$HOME/yyx/W09-D1/bench/A/on"
mkdir -p "$out"
chmod +x ~/yyx/W09-D3/env_record.sh
~/yyx/W09-D3/env_record.sh "$out/env.txt"

for r in 1 2 3 4 5; do
  ~/yyx/W09-D1/measure.sh "$out/run${r}.meta" "$out/run${r}.csv" 10000 -- \
    ./install/dds_bench/lib/dds_bench/dds_bench \
      --frames=10000 --warmup=500 --output="$out/run${r}.csv"
done

python3 ~/yyx/W09-D1/analyze_bench.py "$out"