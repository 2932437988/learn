#!/usr/bin/env bash
# W06-D1 容器入口：先起虚拟显示 + noVNC，再按 MODE 启动三终端里的某一个。
# 由 Dockerfile COPY 到 /usr/local/bin/entrypoint.sh，不要单独放到 workspace。
#
# 用法（docker run 时把 MODE 作为命令传进来）：
#   MODE=source   → 100Hz 数据源（load_source.py）
#   MODE=gui      → Qt 上位机（qt_monitor），浏览器打开 http://localhost:6080/vnc.html 看画面
#   MODE=play     → 回放 bag/bag_demo（需先按教程录好）
#   MODE=demo     → 一次跑齐 source + play + gui，单机自包含演示（默认）
#   MODE=shell    → 只起图形栈后给 bash，方便手动排查
#
# 判据：docker logs 打印 "noVNC ready at http://localhost:6080/vnc.html"；浏览器能看到 GUI。

set -euo pipefail

MODE="${1:-demo}"
VNC_PORT=6080

# --- 1) 虚拟 X server + 窗口管理器 + VNC + noVNC ---
# Xvfb 提供 :99 这块"假屏幕"，Qt 用 xcb 平台插件连上去；无需宿主机有图形界面。
# 屏幕必须比 Qt 窗口大：窗口 resize(1160,860) + 标题栏约 30px + fluxbox 底部
# 任务栏约 25px ≈ 915px 高；原来的 1280x800 会把窗口上半截裁到屏幕外，
# 浏览器里就看不到最上面的状态栏。给到 1400x1024 留出余量（noVNC 的
# resize=scale 会自动把整块屏幕缩放适配浏览器可视区，不会因此装不下）。
Xvfb :99 -screen 0 1400x1024x24 -nolisten tcp &
export DISPLAY=:99
fluxbox &
# x11vnc 把 :99 的内容转成 VNC 流；-nopw 只用于本地演示，端口仅映射到 127.0.0.1。
x11vnc -display :99 -nopw -forever -shared -rfbport 5900 -quiet &
# Ubuntu 的 novnc 包只有 vnc.html，没有 index.html；不补软链的话访问根路径
# 只会看到 "Directory listing for /"。Dockerfile 已建软链，这里再做一次运行期兜底：
# 即使镜像层是旧的，容器一启动也能把 "/" 指到 noVNC 客户端。
if [[ ! -e /usr/share/novnc/index.html ]]; then
  ln -sf /usr/share/novnc/vnc.html /usr/share/novnc/index.html
fi
# websockify 把 VNC(5900) 转成 WebSocket，noVNC 网页就能在浏览器里看。
websockify --web /usr/share/novnc "${VNC_PORT}" localhost:5900 &
echo "noVNC ready at http://localhost:${VNC_PORT}/vnc.html?autoconnect=1&resize=scale （Docker 需 -p ${VNC_PORT}:${VNC_PORT}）"

# 让 ROS 与 colcon 安装空间生效；之后所有 ros2/python 命令都在这个环境里。
# 注意：ROS 的 setup.sh 内部引用了未定义的 AMENT_TRACE_SETUP_FILES，
# 在 set -u 下会报 "unbound variable" 直接退出（ament 官方 issue #148）。
# 所以 source 前后临时关掉 -u，source 完再打开，保留其余部分的严格检查。
set +u
. /opt/ros/humble/setup.sh
. /root/ws/install/setup.sh
set -u

cd /root/ws

case "${MODE}" in
  source)
    exec python3 /root/ws/load_source.py
    ;;
  gui)
    exec ros2 run ros2_monitor qt_monitor
    ;;
  play)
    # bag 在镜像构建后由 build_and_run.sh 挂载进 /root/ws/bag；这里回放它。
    exec ros2 bag play /root/ws/bag/bag_demo --loop
    ;;
  demo)
    # 单机演示：回放随镜像挂载的小 bag（验证"附一份小 bag"可用）+ GUI 同容器。
    # --loop 让 8 秒的 bag 循环播放，画面持续有数据；不用另开数据源终端。
    ros2 bag play /root/ws/bag/bag_demo --loop &
    sleep 2
    exec ros2 run ros2_monitor qt_monitor
    ;;
  shell)
    exec /bin/bash
    ;;
  *)
    echo "Unknown MODE='${MODE}'. 用 source|gui|play|demo|shell" >&2
    exit 2
    ;;
esac
