# W06-D1 · 作品集 #1 容器化：ROS 2 Humble + Qt5 + noVNC
# 放到 ~/yyx/W06-D1/Dockerfile（与 ros2_monitor/、bag/ 同级）
# 构建：cd ~/yyx/W06-D1 && docker build -t ros2-monitor:humble .
#
# 基础镜像选 ros-base 而非 desktop-full：
#   ros:humble-ros-base-jammy 约 260MB，已含 rosbag2/colcon；
#   osrf/ros:humble-desktop-full 约 1.1GB，我们只要 Widgets/Charts，自己装更省。
#   humble 默认就是 jammy(22.04)，带 jammy 后缀是为了锁定 OS 不被 latest 漂移。

FROM ros:humble-ros-base-jammy

ENV DEBIAN_FRONTEND=noninteractive

# 1) 编译与运行依赖：Qt5 Widgets/Charts + X11 客户端库 + VNC/noVNC 图形栈。
#    qtbase5-dev 提供 Widgets 与 xcb 平台插件；libqt5charts5-dev 提供 Charts（jammy 上是 5.15.3）。
#    libxcb-xinerama0 等是 Qt xcb 插件的常见运行期依赖，缺了会报 "Could not load the Qt platform plugin xcb"。
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential \
      qtbase5-dev \
      libqt5charts5-dev \
      libxcb-xinerama0 \
      libxcb-icccm4 \
      libxcb-image0 \
      libxcb-keysyms1 \
      libxcb-render-util0 \
      libxcb-shape0 \
      libxcb-xfixes0 \
      xvfb \
      x11vnc \
      novnc \
      websockify \
      fluxbox \
      x11-utils \
      fontconfig \
      fonts-wqy-zenhei \
      python3-pip \
      procps \
    && fc-cache -fv \
    && rm -rf /var/lib/apt/lists/*

# 2) Ubuntu 的 novnc 包只装 vnc.html / vnc_lite.html，没有 index.html。
#    websockify 的静态服务访问根路径找不到 index.html 就列目录（浏览器显示
#    "Directory listing for /"），所以补一个软链让根路径直接落到 noVNC 客户端。
#    即使不重建镜像，也可以用 /vnc.html 这个官方主入口，见 4.7 与 README。
RUN ln -sf /usr/share/novnc/vnc.html /usr/share/novnc/index.html

# 3) rosdep 已在官方 ros 镜像里 init/update 过，这里只用它在构建期解析 workspace 依赖。
#    工作目录放进镜像，源码随 COPY 进来后一次性 colcon build。
WORKDIR /root/ws
COPY ros2_monitor/ /root/ws/src/ros2_monitor/
COPY load_source.py /root/ws/load_source.py

# 4) 编译：只选 ros2_monitor 一个包。AUTOMOC 会扫描 include/mainwindow.h。
RUN . /opt/ros/humble/setup.sh \
    && colcon build --packages-select ros2_monitor \
    && rm -rf /root/ws/build /root/ws/log

# 5) 启动脚本：拉起 Xvfb+VNC+noVNC，再按 MODE 决定跑数据源 / GUI / bag 回放。
COPY entrypoint.sh /usr/local/bin/entrypoint.sh
RUN chmod +x /usr/local/bin/entrypoint.sh

# Qt 渲染中文要系统里有 CJK 字体，否则显示成方块（tofu）。
# LANG=C.UTF-8 保证 QString 里的中文字节被当 UTF-8 处理；fc-cache 已在上面构建期刷过。
ENV DISPLAY=:99 \
    QT_X11_NO_MITSHM=1 \
    ROS_DISTRO=humble \
    LANG=C.UTF-8

EXPOSE 6080

ENTRYPOINT ["/usr/local/bin/entrypoint.sh"]
CMD ["demo"]
