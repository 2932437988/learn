# 作品集 #1 · ros2_monitor（ROS 2 Humble + Qt 上位机）

一个可在干净环境一条命令起来的 ROS 2 监控上位机Demo：接收 `/odom`、`/scan`、`/image_raw` 三路数据，实时曲线 + 图像 + 状态面板；支持 rosbag 回放控制；100Hz 压测下 UI 不卡。

## 一句话启动（不需要宿主机装 ROS）

```bash
cd ~/yyx/W06-D1 && ./build_and_run.sh
# 浏览器打开 http://127.0.0.1:6080/vnc.html?autoconnect=1&resize=scale
# 看到 Qt 窗口、三条曲线在动、图像有白条（autoconnect=1 省去手点 Connect）
```

> 注意：Ubuntu 的 `novnc` 包没有 `index.html`，只打开 `http://127.0.0.1:6080/` 会看到
> `Directory listing for /` 目录列表——那是静态文件目录，不是 noVNC 客户端。
> 主入口是 `/vnc.html`（镜像里也补了 `index.html` 软链作为兜底）。

停：`docker stop ros2_monitor_demo`；看日志：`docker logs -f ros2_monitor_demo`。

## 技术方案

| 维度 | 选择 | 理由 |
| --- | --- | --- |
| 基础镜像 | `ros:humble-ros-base-jammy` | 官方维护、约 260MB、自带 rosbag2/colcon；jammy=22.04 锁定 OS |
| GUI 依赖 | `qtbase5-dev` + `libqt5charts5-dev` | Widgets/Charts 够用，不装 1.1GB 的 desktop-full |
| 图形显示 | 容器内 Xvfb(1400×1024) + x11vnc + noVNC | 自包含，不依赖宿主机 X server；屏幕大于 Qt 窗口避免顶部裁切 |
| 中文字体 | `fonts-wqy-zenhei` + `LANG=C.UTF-8` | `ros-base` 无 CJK 字体，中文会变方块；装文泉驿（约 10MB）即可，Qt 自动识别 |
| 数据源 | 随附 8 秒小 bag（`bag/bag_demo`）循环回放 | 无需外部发布节点即可演示；也可用 `load_source.py` live 发 |
| 线程模型 | Qt GUI 主线程 + rclcpp executor 线程分离 | 100Hz 下 UI 不被数据回调阻塞 |
| 队列 | SPSC 环形缓存 256 + 批量刷新 + 图像帧缓存 | 见 README-D6 性能对照表（实测持平，诚实记录） |

## 三种运行模式

```bash
# 默认：bag 回放 + GUI（一键脚本用的就是这个）
docker run -d --name demo -p 127.0.0.1:6080:6080 -v "$(pwd)/bag:/root/ws/bag:ro" ros2-monitor:humble demo
# 只跑 GUI，自己在外面发数据
docker run --rm -it --network host -p 127.0.0.1:6080:6080 ros2-monitor:humble gui
# 进容器排查
docker exec -it demo bash
```

## 目录结构

```
W06-D1/
├── Dockerfile              # 镜像定义
├── entrypoint.sh            # 图形栈 + 模式分发
├── build_and_run.sh         # 一键：拷源码→录 bag→build→run
├── .dockerignore
├── load_source.py           # 100Hz 数据源（W06-D1 版：优雅退出无 traceback）
├── bag/bag_demo/            # 8 秒小 bag（首次运行自动生成）
└── ros2_monitor/            # W05-D6 源码（colcon 包）
```

## 自检清单

- [ ] `docker build` 成功，`docker images` 能看到 `ros2-monitor:humble`
- [ ] `./build_and_run.sh` 走到 `----- READY -----`，并打印 `noVNC 页面 ... OK`
- [ ] 浏览器打开 `http://127.0.0.1:6080/vnc.html?autoconnect=1` 能看到 Qt 窗口；若只看到 `Directory listing for /`，说明漏了 `/vnc.html`（首屏可能要等 2~3 秒图形栈起来）
- [ ] Qt 窗口标题栏和最上面的状态栏都在（不被裁切）；三条曲线在动、`image fps` 约 30、`dropped: 0`
- [ ] 中文标签正常显示（不是 `□□□` 方块）；容器里 `fc-list :lang=zh | head -3` 有文泉驿字体输出
- [ ] `ros2 bag info bag/bag_demo` 显示三路 topic 都有消息
- [ ] `docker stop ros2_monitor_demo` 后容器干净退出

## 已知边界

- noVNC 无密码、端口只绑 `127.0.0.1`，仅用于本地演示；勿映射到 `0.0.0.0` 或对公网开放。
- Xvfb 是软件渲染，画面流畅度不如原生 X11；要更高帧率可用宿主机 X11 转发（见教程附录 B）。
- 本机 Windows 无法运行 Docker for Linux 的 ROS 容器；以上命令在 Ubuntu 22.04 宿主机执行。
