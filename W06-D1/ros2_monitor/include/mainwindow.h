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
#include <QSize>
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
  // D6 优化 ②：只在文本真的变化时 setText，避免 Qt 每 tick 重排/重绘同样的字符串。
  void setTextIfChanged(QLabel* label, const QString& text);
  bool stampJumped(QtCharts::QLineSeries* series, std::int64_t stamp_ns,
                   std::int64_t& last_stamp_ns) const;
  void showImage(const ImageFramePtr& frame);

  static constexpr int kMaxPoints = 1200;
  static constexpr double kFpsWindowS = 1.0;
  static constexpr double kWindowS = 10.0;
  static constexpr std::int64_t kJumpNs = 2000000000LL;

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
  QLabel* perf_label_{nullptr};  // D6：刷新统计，压测取证用
  QLabel* image_label_{nullptr};
  QSpinBox* timeout_spin_{nullptr};

  QGroupBox* playback_group_{nullptr};
  QPushButton* pause_button_{nullptr};
  QPushButton* step_button_{nullptr};
  QComboBox* rate_combo_{nullptr};
  QSpinBox* seek_spin_{nullptr};
  QPushButton* seek_button_{nullptr};
  QLabel* playback_label_{nullptr};
  QCheckBox* stamp_axis_check_{nullptr};

  TelemetrySnapshot last_valid_;
  double elapsed_s_{0.0};
  double curve_t_{0.0};
  bool odom_was_online_{true};
  bool scan_was_online_{true};
  int tick_count_{0};

  std::int64_t last_odom_stamp_ns_{0};
  std::int64_t last_scan_stamp_ns_{0};

  std::uint64_t fps_last_count_{0};
  std::uint64_t dropped_last_{0};
  double fps_last_t_{0.0};
  double image_fps_{0.0};
  double dropped_rate_{0.0};

  // D6 优化 ③：图像缩放是主线程最重的 CPU 操作。缓存「上一次画过的帧指针 + label 尺寸」，
  // 同一帧、同一尺寸不重复 scaled/fromImage——100Hz odom 每 tick 都带旧 image，
  // 不缓存就会把同一张图缩放 30 次/秒。
  ImageFramePtr last_drawn_image_;
  QSize last_drawn_size_;

  // D6 统计：setText 实做/跳过次数、图像缩放实做/跳过次数，压测时写进 README 对照表。
  std::uint64_t text_set_count_{0};
  std::uint64_t text_skip_count_{0};
  std::uint64_t image_scale_count_{0};
  std::uint64_t image_scale_skip_count_{0};
  double perf_last_t_{0.0};
};
