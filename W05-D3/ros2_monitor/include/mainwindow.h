#pragma once

#include <QCloseEvent>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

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

 private:
  void appendPoint(QtCharts::QLineSeries* series, double x, double y);
  void refreshAxisY(QtCharts::QLineSeries* series, QtCharts::QValueAxis* axis, double pad);
  void refreshStatus();

  static constexpr int kMaxPoints = 300;   // 30Hz × 10s 滚动窗口，内存有界
  static constexpr int kTimeoutMs = 500;   // 超过 500ms 没数据判为断连

  RosBridge bridge_;
  QTimer timer_;

  QtCharts::QLineSeries* odom_series_{nullptr};
  QtCharts::QLineSeries* scan_series_{nullptr};
  // 两个 chart 各需一个 X 轴对象：一个 QAbstractAxis 不能同时属于两个 chart。
  QtCharts::QValueAxis* axis_x_odom_{nullptr};
  QtCharts::QValueAxis* axis_x_scan_{nullptr};
  QtCharts::QValueAxis* axis_y_odom_{nullptr};
  QtCharts::QValueAxis* axis_y_scan_{nullptr};

  QLabel* status_label_{nullptr};
  QLabel* detail_label_{nullptr};

  double elapsed_s_{0.0};
  int tick_count_{0};
};
