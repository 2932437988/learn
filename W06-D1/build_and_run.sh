#!/usr/bin/env bash
# W06-D1 · 作品集 #1 一键构建 + 启动脚本
# 放到 ~/yyx/W06-D1/build_and_run.sh，chmod +x 后运行。
# 在 Ubuntu 22.04 宿主机（装好 Docker）执行，全程不需要宿主机装 ROS。
#
# 做了四件事：
#   1) 从 W05-D6 拷源码到 W06-D1（先拷贝再改，保留 D6 基线）
#   2) 若 bag/ 为空，用一次性容器录一段 8 秒小 bag（/odom /scan /image_raw）
#   3) docker build 镜像 ros2-monitor:humble
#   4) docker run 启动 demo（数据源 + GUI），浏览器看 http://127.0.0.1:6080/vnc.html
#      （带 autoconnect=1 参数时打开页面就自动连上，不需要手点 Connect）
#
# 判据：脚本走到 "READY"，HTTP 判据通过；浏览器能看到 Qt 窗口、三条曲线在动、图像有白条。

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE="ros2-monitor:humble"
VNC_PORT=6080

echo "[1/4] 检查 Docker ..."
if ! command -v docker >/dev/null 2>&1; then
  echo "ERROR: 没找到 docker。按教程 2.3 用 Ubuntu 自带源安装："
  echo "  sudo apt update && sudo apt install -y docker.io"
  echo "  sudo usermod -aG docker \$USER   # newgrp docker 或重新登录生效"
  exit 1
fi
docker info >/dev/null 2>&1 || { echo "ERROR: docker daemon 未运行或无权限（要不要 sudo/usermod）"; exit 1; }
echo "      docker $(docker --version | awk '{print $3}') OK"

echo "[2/4] 从 W05-D6 拷源码（若当前目录还没有 ros2_monitor/）..."
if [[ ! -d "${HERE}/ros2_monitor" ]]; then
  SRC="${HOME}/yyx/W05-D6/ros2_monitor"
  [[ -d "${SRC}" ]] || { echo "ERROR: 找不到 ${SRC}，先完成 W05-D6"; exit 1; }
  mkdir -p "${HERE}/ros2_monitor"
  cp -a "${SRC}/." "${HERE}/ros2_monitor/"
  rm -rf "${HERE}/ros2_monitor/build" "${HERE}/ros2_monitor/install" "${HERE}/ros2_monitor/log"
  echo "      已拷贝（构建产物已剔除）"
else
  echo "      ros2_monitor/ 已存在，跳过拷贝"
fi
[[ -f "${HERE}/load_source.py" ]] || { echo "ERROR: 缺 load_source.py，从 W05-D6 拷一份到本目录"; exit 1; }

echo "[3/4] 若 bag 为空，录一段 8 秒小 bag ..."
mkdir -p "${HERE}/bag"
# 判据必须能证伪：只有 metadata.yaml 存在才算有效 bag，空目录不算。
# 上次录制失败会留下空 bag_demo/，若不清掉下次会被误判为"已录过"而永远跳过。
if [[ ! -f "${HERE}/bag/bag_demo/metadata.yaml" ]]; then
  rm -rf "${HERE}/bag/bag_demo"
  echo "      录制 8 秒小 bag（首次或上次残留无效目录）..."
  docker run --rm \
    -v "${HERE}/load_source.py:/tmp/load_source.py:ro" \
    -v "${HERE}/bag:/out" \
    --entrypoint /bin/bash \
    ros:humble-ros-base-jammy -c '
      set -e
      . /opt/ros/humble/setup.sh
      python3 /tmp/load_source.py &
      SRC_PID=$!
      sleep 2
      # Humble 的 ros2 bag record 不接受 --topics；topic 直接作为位置参数列出。
      # timeout 到点返回 124 是预期行为，用 true 吞掉，但随后必须用 bag info + metadata 验证结果。
      timeout -s INT 8 ros2 bag record -o /out/bag_demo /odom /scan /image_raw || true
      kill "$SRC_PID" 2>/dev/null || true
      echo "----- ros2 bag info -----"
      ros2 bag info /out/bag_demo || true
      test -f /out/bag_demo/metadata.yaml
    '
  [[ -f "${HERE}/bag/bag_demo/metadata.yaml" ]] || {
    echo "ERROR: bag 录制失败，metadata.yaml 未生成；检查上面的 ros2 bag record 报错"
    exit 1
  }
  echo "      bag 已录到 ${HERE}/bag/bag_demo/（metadata.yaml 齐全）"
else
  echo "      bag 已存在且 metadata.yaml 齐全，跳过录制（要重录先 rm -rf ${HERE}/bag/bag_demo）"
fi

echo "[4/4] 构建镜像并启动 demo ..."
docker build -t "${IMAGE}" "${HERE}"
# -p 只绑 127.0.0.1，noVNC 无密码仅用于本机演示；不要对公网开放 6080。
docker rm -f ros2_monitor_demo >/dev/null 2>&1 || true
docker run -d --name ros2_monitor_demo \
  -p 127.0.0.1:${VNC_PORT}:${VNC_PORT} \
  -v "${HERE}/bag:/root/ws/bag:ro" \
  "${IMAGE}" demo

echo "等待容器起图形栈 ..."
sleep 3
docker ps --filter name=ros2_monitor_demo --format 'table {{.Names}}\t{{.Status}}\t{{.Ports}}'
echo "----- 容器日志（确认 noVNC ready） -----"
docker logs ros2_monitor_demo 2>&1 | tail -20 || true

# 可证伪的 HTTP 判据：noVNC 包没有 index.html，根路径 "/" 会列目录；
# 真正的主入口是 /vnc.html。这里检查它返回的是 noVNC 页面而非目录列表。
echo "----- noVNC 页面判据 -----"
if command -v curl >/dev/null 2>&1; then
  NOVNC_URL="http://127.0.0.1:${VNC_PORT}/vnc.html"
  PAGE="$(curl -fsS "${NOVNC_URL}" 2>/dev/null || true)"
  if [[ "${PAGE}" == *noVNC* ]]; then
    echo "      ${NOVNC_URL} 返回 noVNC 页面，OK"
  else
    echo "ERROR: ${NOVNC_URL} 未返回 noVNC 页面（可能只看到目录列表）"
    echo "       检查 docker logs 与 entrypoint.sh 里的 --web 路径"
    exit 1
  fi
else
  echo "      本机没有 curl，跳过 HTTP 判据；请手动打开浏览器确认"
fi

echo "----- READY -----"
echo "浏览器打开： http://127.0.0.1:${VNC_PORT}/vnc.html?autoconnect=1&resize=scale"
echo "             （Ubuntu novnc 包没有 index.html，不要只开根路径，会看到目录列表）"
echo "停止：       docker stop ros2_monitor_demo"
echo "看日志：     docker logs -f ros2_monitor_demo"
echo "进容器排查： docker exec -it ros2_monitor_demo bash"
