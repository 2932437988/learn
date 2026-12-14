#pragma once

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFont>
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

#include <cstdint>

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
  void onPauseClicked();
  void onStepClicked();
  void onRateActivated(int index);
  void onSeekClicked();
  void onStampAxisToggled(int state);

 private:
  void appendPoint(QtCharts::QLineSeries* series, double x, double y);
  void refreshAxisY(QtCharts::QLineSeries* series, QtCharts::QValueAxis* axis, double pad);
  void refreshStatus();
  void refreshPlaybackUi();
  // D5：检测 seek 造成的 stamp 倒退/大跳，跳变时清空对应曲线，避免跨越跳转连一条假线。
  bool stampJumped(QtCharts::QLineSeries* series, std::int64_t stamp_ns,
                   std::int64_t& last_stamp_ns) const;
  void showImage(const ImageFramePtr& frame);

  // 覆盖 10s 滚动窗口：odom 100Hz 需 1000 点，留余量取 1200；
  // 太小会把窗口左侧的老点提前裁掉，曲线看起来只占右侧一小段。
  static constexpr int kMaxPoints = 1200;
  static constexpr double kFpsWindowS = 1.0;
  static constexpr double kWindowS = 10.0;  // 曲线横轴窗口（秒，bag 时间）
  static constexpr std::int64_t kJumpNs = 2000000000LL;  // 相邻 stamp 倒退/跳跃超 2s 视为 seek

  RosBridge bridge_;
  QTimer timer_;

  QtCharts::QChart* odom_chart_{nullptr};
  QtCharts::QChart* scan_chart_{nullptr};
  QtCharts::QLineSeries* odom_series_{nullptr};
  QtCharts::QLineSeries* scan_series_{nullptr};
  QtCharts::QValueAxis* axis_x_odom_{nullptr};
  QtCharts::QValueAxis* axis_x_scan_{nullptr};
  QtCharts::QValueAxis* axis_y_odom_{nullptr};
  QtCharts::QValueAxis* axis_y_scan_{nullptr};

  QLabel* status_label_{nullptr};
  QLabel* qos_label_{nullptr};
  QLabel* detail_label_{nullptr};
  QLabel* image_fps_label_{nullptr};
  QLabel* image_label_{nullptr};
  QSpinBox* timeout_spin_{nullptr};

  // D5 回放控制面板
  QGroupBox* playback_group_{nullptr};
  QPushButton* pause_button_{nullptr};
  QPushButton* step_button_{nullptr};
  QComboBox* rate_combo_{nullptr};
  QSpinBox* seek_spin_{nullptr};
  QPushButton* seek_button_{nullptr};
  QLabel* playback_label_{nullptr};
  QCheckBox* stamp_axis_check_{nullptr};  // 勾选=横轴用 bag stamp；不勾=回到 D4 本地时间

  TelemetrySnapshot last_valid_;
  double elapsed_s_{0.0};   // 墙钟：只给 fps/dropped 的时间窗
  double curve_t_{0.0};     // D4 本地数据时间：stamp 未勾选时的横轴
  bool odom_was_online_{true};
  bool scan_was_online_{true};
  int tick_count_{0};

  // D5：各路上一次画点的 stamp，用于识别 seek 跳变
  std::int64_t last_odom_stamp_ns_{0};
  std::int64_t last_scan_stamp_ns_{0};

  std::uint64_t fps_last_count_{0};
  std::uint64_t dropped_last_{0};
  double fps_last_t_{0.0};
  double image_fps_{0.0};
  double dropped_rate_{0.0};
};
