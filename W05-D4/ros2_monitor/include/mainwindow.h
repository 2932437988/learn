#pragma once

#include <QCloseEvent>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <QtCharts/QChart>
#include <QtCharts/QChartView>
#include <QtCharts/QLineSeries>
#include <QtCharts/QValueAxis>

#include "telemetry.hpp"

class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  explicit MainWindow(QWidget* parent = nullptr);

 protected:
  void closeEvent(QCloseEvent* event) override;

 private slots:
  void onTimeout();
  void onTimeoutChanged(int value_ms);

 private:
  void appendPoint(QtCharts::QLineSeries* series, double x, double y);
  void refreshAxisY(QtCharts::QLineSeries* series, QtCharts::QValueAxis* axis, double pad);
  void refreshStatus();
  void showImage(const ImageFramePtr& frame);

  static constexpr int kMaxPoints = 300;   // 30Hz × 10s 滚动窗口，内存有界
  static constexpr double kFpsWindowS = 1.0;

  RosBridge bridge_;
  QTimer timer_;

  QtCharts::QChart* odom_chart_{nullptr};    // 存指针：断连时把标题改成 "[STALE]"
  QtCharts::QChart* scan_chart_{nullptr};
  QtCharts::QLineSeries* odom_series_{nullptr};
  QtCharts::QLineSeries* scan_series_{nullptr};
  QtCharts::QValueAxis* axis_x_odom_{nullptr};
  QtCharts::QValueAxis* axis_x_scan_{nullptr};
  QtCharts::QValueAxis* axis_y_odom_{nullptr};
  QtCharts::QValueAxis* axis_y_scan_{nullptr};

  // 状态面板（D4 新增）：整体在线状态、QoS 摘要、丢帧率、图像帧率。
  QLabel* status_label_{nullptr};
  QLabel* qos_label_{nullptr};
  QLabel* detail_label_{nullptr};
  QLabel* image_fps_label_{nullptr};
  QLabel* image_label_{nullptr};       // 显示 /image_raw 的 QPixmap

  QSpinBox* timeout_spin_{nullptr};    // 参数在线调整：断连阈值 ms

  // 最近一次有效快照：队列空时保留它，不用全 0 局部快照。
  // 否则停掉部分数据源后，detail 数字会在真实值与 0 间跳变、image size 偶尔显示 0x0。
  TelemetrySnapshot last_valid_;
  double elapsed_s_{0.0};   // 墙钟：每个 UI tick 都推进，仅用于 fps/dropped 的时间窗
  double curve_t_{0.0};     // 数据时间：只有对应通道还在更新才推进，停源后冻结
  bool odom_was_online_{true};  // 记录上次在线态，仅在翻转时改图表标题，避免每 tick 重绘
  bool scan_was_online_{true};
  int tick_count_{0};

  // 帧率统计：本地到达计数 + 时间窗（不用 header.stamp）。
  std::uint64_t fps_last_count_{0};
  std::uint64_t dropped_last_{0};
  double fps_last_t_{0.0};
  double image_fps_{0.0};
  double dropped_rate_{0.0};
};
