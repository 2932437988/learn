# W04-D5 可视化面板配置

## 数据来源
- bag：`~/yyx/W04-D4/bags/w04_d4_demo/`（sqlite3，topic：`/scan` `/odom` `/image_raw`）
- 生成方式：见 `W04-D4-rosbag2与MCAP-学习教程-20261210.md` 的 4.4

## 布局文件
- `foxglove_layout.json`：Foxglove 桌面版布局，含 3D / Plot / Image / Raw Messages 四类面板。
  - 导入：Layouts → Import from file...
  - 打开 bag 时用 `Ctrl+O` 选 `w04_d4_demo_0.db3`（数据文件，非目录）
- `plotjuggler_layout.xml`：PlotJuggler 3.x 布局，画 `/odom` 的线速度与位置曲线。
  - 导入：File → Load Layout...
  - 加载 bag 用 File → Load Data File... 选 bag 目录里的 `metadata.yaml`（不是 `w04_d4_demo_0.db3`）

## 工具版本
- Foxglove Studio（.deb 安装，登录免费账号以导出布局）
- ros-humble-plotjuggler-ros（3.x）

## 注意
- 布局只记录面板与字段配置，不含 bag 数据；两份布局依赖上面的 bag 才能看到曲线。
- `foxglove_view.png` 等截图为本地证据，不入库。
