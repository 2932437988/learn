#include "mainwindow.h"

#include <QtCharts/QChart>
#include <QDebug>
#include <QImage>
#include <QtGlobal>
#include <QPixmap>
#include <QPainter>
#include <QSize>

#include <algorithm>
#include <cmath>

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  auto* central = new QWidget(this);
  auto* layout = new QVBoxLayout(central);
  layout->setContentsMargins(9, 9, 9, 9);
  layout->setSpacing(6);

  // ---- 状态与控制 ----
  auto* status_group = new QGroupBox("状态与控制", central);
  status_group->setStyleSheet(
      "QGroupBox { border: 1px solid #c8c8c8; border-radius: 4px; margin-top: 6px; }"
      "QGroupBox::title { subcontrol-origin: margin; left: 8px; }");
  auto* status_layout = new QVBoxLayout(status_group);
  status_layout->setContentsMargins(10, 10, 10, 8);
  status_layout->setSpacing(3);

  status_label_ = new QLabel("STATUS: waiting ...", status_group);
  qos_label_ = new QLabel(QString("QoS: %1").arg(RosBridge::qosSummary()), status_group);
  detail_label_ = new QLabel("odom: -  scan: -  dropped: 0 (+0/s)", status_group);
  image_fps_label_ = new QLabel("image fps: 0.0", status_group);
  perf_label_ = new QLabel("ui: set 0 / skip 0 | img: scale 0 / skip 0", status_group);
  perf_label_->setStyleSheet("QLabel { color: #606060; }");
  status_layout->addWidget(status_label_);
  status_layout->addWidget(qos_label_);
  status_layout->addWidget(detail_label_);
  status_layout->addWidget(image_fps_label_);
  status_layout->addWidget(perf_label_);

  auto* param_row = new QHBoxLayout();
  param_row->addWidget(new QLabel("status_timeout_ms:", status_group));
  timeout_spin_ = new QSpinBox(status_group);
  timeout_spin_->setRange(100, 5000);
  timeout_spin_->setSingleStep(100);
  timeout_spin_->setValue(RosBridge::kDefaultTimeoutMs);
  timeout_spin_->setFixedWidth(80);
  param_row->addWidget(timeout_spin_);
  param_row->addStretch(1);
  auto* quit_button = new QPushButton("quit", status_group);
  param_row->addWidget(quit_button);
  status_layout->addLayout(param_row);
  layout->addWidget(status_group);

  // ---- D5 回放控制条：暂停/继续、单步、倍速、跳转、状态 ----
  playback_group_ = new QGroupBox("回放控制（控制 ros2 bag play 的 player）", central);
  playback_group_->setStyleSheet(status_group->styleSheet());
  auto* pb_layout = new QHBoxLayout(playback_group_);
  pb_layout->setContentsMargins(10, 10, 10, 8);
  pb_layout->setSpacing(8);

  pause_button_ = new QPushButton("暂停", playback_group_);
  pause_button_->setFixedWidth(70);
  step_button_ = new QPushButton("单步", playback_group_);
  step_button_->setFixedWidth(60);
  step_button_->setToolTip("暂停状态下推进一步，精确定位现场问题时刻");
  pb_layout->addWidget(pause_button_);
  pb_layout->addWidget(step_button_);

  pb_layout->addWidget(new QLabel("倍速:", playback_group_));
  rate_combo_ = new QComboBox(playback_group_);
  rate_combo_->addItem("0.5x");
  rate_combo_->addItem("1.0x");
  rate_combo_->addItem("2.0x");
  rate_combo_->addItem("4.0x");
  rate_combo_->setCurrentIndex(1);
  rate_combo_->setFixedWidth(80);
  pb_layout->addWidget(rate_combo_);

  pb_layout->addStretch(1);
  pb_layout->addWidget(new QLabel("跳转到秒:", playback_group_));
  seek_spin_ = new QSpinBox(playback_group_);
  seek_spin_->setRange(0, 3600);
  seek_spin_->setFixedWidth(75);
  pb_layout->addWidget(seek_spin_);
  seek_button_ = new QPushButton("跳转", playback_group_);
  seek_button_->setFixedWidth(60);
  pb_layout->addWidget(seek_button_);

  playback_label_ = new QLabel("player: offline", playback_group_);
  playback_label_->setMinimumWidth(230);
  pb_layout->addWidget(playback_label_);
  layout->addWidget(playback_group_);

  // ---- 图像显示 ----
  image_label_ = new QLabel("no image yet", central);
  image_label_->setAlignment(Qt::AlignCenter);
  image_label_->setMinimumHeight(200);
  image_label_->setScaledContents(false);
  image_label_->setStyleSheet(
      "QLabel { border: 1px solid #c8c8c8; border-radius: 4px;"
      " background: #f0f0f0; color: #808080; }");
  layout->addWidget(image_label_, 2);

  // ---- 两条曲线并排 ----
  auto* charts_row = new QHBoxLayout();

  odom_series_ = new QtCharts::QLineSeries(this);
  odom_series_->setName("odom_x [m]");
  odom_chart_ = new QtCharts::QChart();
  odom_chart_->setTitle("/odom position x  (bag time)");
  odom_chart_->addSeries(odom_series_);
  axis_x_odom_ = new QtCharts::QValueAxis(this);
  axis_x_odom_->setTitleText("bag time [s]");
  axis_x_odom_->setRange(0.0, kWindowS);
  axis_x_odom_->setLabelFormat("%.0f");
  // 刻度数 5（默认）：10 秒窗口每 2.5 秒一格。别为「疏朗」加到 6——
  // 图表被压矮时标签区放不下 6 个刻度，Qt Charts 会把标签渲染成省略号 "..."。
  axis_x_odom_->setTickCount(5);
  axis_y_odom_ = new QtCharts::QValueAxis(this);
  axis_y_odom_->setTitleText("x [m]");
  odom_chart_->addAxis(axis_x_odom_, Qt::AlignBottom);
  odom_chart_->addAxis(axis_y_odom_, Qt::AlignLeft);
  const bool odom_x_ok = odom_series_->attachAxis(axis_x_odom_);
  const bool odom_y_ok = odom_series_->attachAxis(axis_y_odom_);
  if (!odom_x_ok || !odom_y_ok) {
    qWarning() << "odom series failed to attach axes";
  }
  odom_chart_->legend()->hide();
  odom_chart_->setTitleFont(QFont("sans-serif", 11));
  axis_x_odom_->setLabelsFont(QFont("sans-serif", 10));
  axis_x_odom_->setTitleFont(QFont("sans-serif", 10));
  axis_y_odom_->setLabelsFont(QFont("sans-serif", 10));
  axis_y_odom_->setTitleFont(QFont("sans-serif", 10));
  auto* odom_view = new QtCharts::QChartView(odom_chart_, central);
  odom_view->setRenderHint(QPainter::Antialiasing);
  // 高度必须 ≥200：回放面板已占掉顶部空间，图表再压到 180 横轴标签区放不下，刻度会显示成 "..."。
  odom_view->setMinimumHeight(220);
  charts_row->addWidget(odom_view, 1);

  scan_series_ = new QtCharts::QLineSeries(this);
  scan_series_->setName("scan_min [m]");
  scan_chart_ = new QtCharts::QChart();
  scan_chart_->setTitle("/scan nearest range  (bag time)");
  scan_chart_->addSeries(scan_series_);
  axis_x_scan_ = new QtCharts::QValueAxis(this);
  axis_x_scan_->setTitleText("bag time [s]");
  axis_x_scan_->setRange(0.0, kWindowS);
  axis_x_scan_->setLabelFormat("%.0f");
  axis_x_scan_->setTickCount(5);  // 同 odom：图表压矮时 6 个刻度会变省略号
  axis_y_scan_ = new QtCharts::QValueAxis(this);
  axis_y_scan_->setTitleText("range [m]");
  scan_chart_->addAxis(axis_x_scan_, Qt::AlignBottom);
  scan_chart_->addAxis(axis_y_scan_, Qt::AlignLeft);
  const bool scan_x_ok = scan_series_->attachAxis(axis_x_scan_);
  const bool scan_y_ok = scan_series_->attachAxis(axis_y_scan_);
  if (!scan_x_ok || !scan_y_ok) {
    qWarning() << "scan series failed to attach axes";
  }
  scan_chart_->legend()->hide();
  scan_chart_->setTitleFont(QFont("sans-serif", 11));
  axis_x_scan_->setLabelsFont(QFont("sans-serif", 10));
  axis_x_scan_->setTitleFont(QFont("sans-serif", 10));
  axis_y_scan_->setLabelsFont(QFont("sans-serif", 10));
  axis_y_scan_->setTitleFont(QFont("sans-serif", 10));
  auto* scan_view = new QtCharts::QChartView(scan_chart_, central);
  scan_view->setRenderHint(QPainter::Antialiasing);
  scan_view->setMinimumHeight(220);  // 同 odom，给横轴标签留足高度
  charts_row->addWidget(scan_view, 1);
  layout->addLayout(charts_row, 1);

  // D5：横轴时间基准开关。默认勾选（bag 时间）；取消勾选回到 D4 本地时间，方便对比。
  auto* axis_row = new QHBoxLayout();
  axis_row->addStretch(1);
  stamp_axis_check_ = new QCheckBox("横轴用 bag 时间戳（取消则回到 D4 本地时间）", central);
  stamp_axis_check_->setChecked(true);
  axis_row->addWidget(stamp_axis_check_);
  layout->addLayout(axis_row);

  setCentralWidget(central);
  setWindowTitle("ROS2 Monitor - Replay Control");
  resize(1160, 860);  // 窗口加高，容纳两张 220px 图表 + 回放面板，避免图表被挤压

  connect(quit_button, &QPushButton::clicked, this, &QWidget::close);
  connect(&timer_, &QTimer::timeout, this, &MainWindow::onTimeout);
  connect(timeout_spin_, qOverload<int>(&QSpinBox::valueChanged),
          this, &MainWindow::onTimeoutChanged);
  connect(pause_button_, &QPushButton::clicked, this, &MainWindow::onPauseClicked);
  connect(step_button_, &QPushButton::clicked, this, &MainWindow::onStepClicked);
  connect(rate_combo_, qOverload<int>(&QComboBox::activated), this, &MainWindow::onRateActivated);
  connect(seek_button_, &QPushButton::clicked, this, &MainWindow::onSeekClicked);
  connect(stamp_axis_check_, &QCheckBox::stateChanged, this, &MainWindow::onStampAxisToggled);

  bridge_.start();
  timer_.start(33);
}

void MainWindow::closeEvent(QCloseEvent* event) {
  timer_.stop();
  bridge_.stop();
  QMainWindow::closeEvent(event);
}

void MainWindow::onTimeoutChanged(int value_ms) {
  bridge_.requestTimeoutMs(value_ms);
}

void MainWindow::onPauseClicked() {
  bridge_.requestBag(BagCommand::TogglePause);
}

void MainWindow::onStepClicked() {
  bridge_.requestBag(BagCommand::PlayNext);
}

void MainWindow::onRateActivated(int index) {
  // combo 顺序：0.5 / 1.0 / 2.0 / 4.0；用表格映射，别从字符串解析。
  static constexpr double kRates[] = {0.5, 1.0, 2.0, 4.0};
  if (index >= 0 && index < static_cast<int>(sizeof(kRates) / sizeof(kRates[0]))) {
    bridge_.requestBag(BagCommand::SetRate, kRates[index]);
  }
}

void MainWindow::onSeekClicked() {
  bridge_.requestBag(BagCommand::Seek, static_cast<double>(seek_spin_->value()));
}

void MainWindow::onStampAxisToggled(int state) {
  // 切换基准时清空曲线，避免把 bag 时间和本地时间的点连在一起。
  odom_series_->clear();
  scan_series_->clear();
  last_odom_stamp_ns_ = 0;
  last_scan_stamp_ns_ = 0;
  curve_t_ = 0.0;
  Q_UNUSED(state);
}

void MainWindow::setTextIfChanged(QLabel* label, const QString& text) {
  // D6 批量刷新核心：QLabel::setText 即使内容相同也会触发重排/重绘。
  // 100Hz 数据下 30Hz UI tick 反复 set 同样字符串是纯浪费，比较后再 set。
  if (label->text() == text) {
    ++text_skip_count_;
    return;
  }
  label->setText(text);
  ++text_set_count_;
}

void MainWindow::appendPoint(QtCharts::QLineSeries* series, double x, double y) {
  series->append(x, y);
  while (series->count() > kMaxPoints) {
    series->remove(0);
  }
}

void MainWindow::refreshAxisY(QtCharts::QLineSeries* series,
                              QtCharts::QValueAxis* axis, double pad) {
  if (series->count() == 0) {
    return;
  }
  double lo = series->at(0).y();
  double hi = lo;
  for (int i = 1; i < series->count(); ++i) {
    const double y = series->at(i).y();
    lo = std::min(lo, y);
    hi = std::max(hi, y);
  }
  if (hi - lo < 2.0 * pad) {
    const double mid = (lo + hi) / 2.0;
    lo = mid - pad;
    hi = mid + pad;
  }
  axis->setRange(lo - pad, hi + pad);
}

bool MainWindow::stampJumped(QtCharts::QLineSeries* series, std::int64_t stamp_ns,
                             std::int64_t& last_stamp_ns) const {
  if (last_stamp_ns == 0) {
    last_stamp_ns = stamp_ns;
    return false;
  }
  const std::int64_t delta = stamp_ns - last_stamp_ns;
  last_stamp_ns = stamp_ns;
  if (delta < -kJumpNs || delta > kJumpNs) {
    series->clear();  // seek/循环导致 stamp 回退或大跳，断笔重画
    return true;
  }
  return false;
}

void MainWindow::showImage(const ImageFramePtr& frame) {
  if (!frame || frame->width == 0 || frame->height == 0) {
    return;
  }
  // D6 优化 ③：同一帧 + 同一 label 尺寸，跳过 scaled/fromImage。
  const QSize target = image_label_->size();
  if (frame == last_drawn_image_ && target == last_drawn_size_) {
    ++image_scale_skip_count_;
    return;
  }
  ++image_scale_count_;
  last_drawn_image_ = frame;
  last_drawn_size_ = target;

  const std::size_t need = static_cast<std::size_t>(frame->step) * frame->height;
  if (frame->data.size() < need) {
    return;
  }
  QImage::Format fmt = QImage::Format_Invalid;
  if (frame->encoding == 0) {
    fmt = QImage::Format_RGB888;
  } else if (frame->encoding == 1) {
    fmt = QImage::Format_BGR888;
  } else if (frame->encoding == 2) {
    fmt = QImage::Format_Grayscale8;
  }
  if (fmt == QImage::Format_Invalid) {
    return;
  }
  QImage img(reinterpret_cast<const uchar*>(frame->data.data()),
             static_cast<int>(frame->width),
             static_cast<int>(frame->height),
             static_cast<int>(frame->step),
             fmt);
  if (img.isNull()) {
    return;
  }
  const QPixmap pix = QPixmap::fromImage(
      img.scaled(target, Qt::KeepAspectRatio, Qt::FastTransformation));
  image_label_->setPixmap(pix);
}

void MainWindow::refreshStatus() {
  const auto timeout = std::chrono::milliseconds(bridge_.statusTimeoutMs());
  const bool odom_ok = bridge_.odomAlive(timeout);
  const bool scan_ok = bridge_.scanAlive(timeout);
  const bool image_ok = bridge_.imageAlive(timeout);

  if (odom_ok && scan_ok && image_ok) {
    setTextIfChanged(status_label_, "STATUS: OK (odom/scan/image alive)");
    status_label_->setStyleSheet("QLabel { color: green; }");
  } else {
    QString lost;
    if (!odom_ok) lost += "/odom ";
    if (!scan_ok) lost += "/scan ";
    if (!image_ok) lost += "/image_raw ";
    setTextIfChanged(status_label_, QString("STATUS: STALE - no data: %1").arg(lost));
    status_label_->setStyleSheet("QLabel { color: red; font-weight: bold; }");
  }

  if (odom_ok != odom_was_online_) {
    odom_chart_->setTitle(odom_ok ? "/odom position x  (bag time)"
                                  : "/odom position x  [STALE]");
    odom_was_online_ = odom_ok;
  }
  if (scan_ok != scan_was_online_) {
    scan_chart_->setTitle(scan_ok ? "/scan nearest range  (bag time)"
                                  : "/scan nearest range  [STALE]");
    scan_was_online_ = scan_ok;
  }
}

void MainWindow::refreshPlaybackUi() {
  const bool ready = bridge_.bagServiceReady();
  const bool paused = bridge_.bagPaused();
  // 当前回放位置取最近一帧的 stamp 相对首帧（不另开 service，零额外开销）。
  const std::int64_t first = bridge_.firstStampNs();
  const std::int64_t now = last_valid_.stamp_ns;
  double bag_t = 0.0;
  if (first > 0 && now >= first) {
    bag_t = static_cast<double>(now - first) / 1e9;
  }
  setTextIfChanged(
      playback_label_,
      QString("player: %1 | %2 | rate %3x | t=%4s")
          .arg(ready ? "online" : "offline")
          .arg(paused ? "PAUSED" : "RUNNING")
          .arg(bridge_.bagRate(), 0, 'f', 1)
          .arg(bag_t, 0, 'f', 1));
  playback_label_->setStyleSheet(ready ? "QLabel { color: #1a6b1a; }"
                                       : "QLabel { color: #a0a0a0; }");
  pause_button_->setText(paused ? "继续" : "暂停");
  step_button_->setEnabled(ready && paused);  // play_next 只在暂停态有意义
}

void MainWindow::onTimeout() {
  elapsed_s_ += 0.033;  // 墙钟，只给 fps/dropped 时间窗

  TelemetrySnapshot snap;
  bool any = false;
  while (bridge_.take(snap)) {
    last_valid_ = snap;
    any = true;
  }

  const auto timeout = std::chrono::milliseconds(bridge_.statusTimeoutMs());
  const bool odom_ok = bridge_.odomAlive(timeout);
  const bool scan_ok = bridge_.scanAlive(timeout);
  const bool image_ok = bridge_.imageAlive(timeout);
  const bool use_stamp = stamp_axis_check_->isChecked();

  // 曲线横轴：勾选时用消息 stamp（回放时间轴），否则用 D4 本地时间 curve_t_。
  // 关键：倍速播放只压缩墙钟、不改 stamp，所以用 stamp 画出来的曲线形状与 1x 完全一致。
  if (any && (odom_ok || scan_ok)) {
    if (use_stamp) {
      const std::int64_t first = bridge_.firstStampNs();
      if (first > 0) {
        if (odom_ok && last_valid_.odom_stamp_ns > 0) {
          stampJumped(odom_series_, last_valid_.odom_stamp_ns, last_odom_stamp_ns_);
          const double x = static_cast<double>(last_valid_.odom_stamp_ns - first) / 1e9;
          if (x >= 0.0) {
            appendPoint(odom_series_, x, last_valid_.odom_x);
            // 真正的滚动窗口：跟随 bag 时间前进，x-10 ~ x。
            // 不能写成 std::min(kWindowS, x)——那样 t 恒 ≤10，轴被钉死在 0~10，
            // x>10 的点画到窗口外，曲线只剩右侧一小段。
            axis_x_odom_->setRange(std::max(0.0, x - kWindowS), std::max(kWindowS, x));
            refreshAxisY(odom_series_, axis_y_odom_, 0.5);
          }
        }
        if (scan_ok && last_valid_.scan_stamp_ns > 0) {
          stampJumped(scan_series_, last_valid_.scan_stamp_ns, last_scan_stamp_ns_);
          const double x = static_cast<double>(last_valid_.scan_stamp_ns - first) / 1e9;
          if (x >= 0.0) {
            appendPoint(scan_series_, x, static_cast<double>(last_valid_.scan_min_range));
            // 同 odom：滚动窗口跟随 bag 时间，不能用 std::min 钳死在 0~10。
            axis_x_scan_->setRange(std::max(0.0, x - kWindowS), std::max(kWindowS, x));
            refreshAxisY(scan_series_, axis_y_scan_, 0.2);
          }
        }
      }
    } else {
      curve_t_ += 0.033;
      if (odom_ok) {
        appendPoint(odom_series_, curve_t_, last_valid_.odom_x);
        if (curve_t_ > kWindowS) {
          axis_x_odom_->setRange(curve_t_ - kWindowS, curve_t_);
        }
        refreshAxisY(odom_series_, axis_y_odom_, 0.5);
      }
      if (scan_ok) {
        appendPoint(scan_series_, curve_t_, static_cast<double>(last_valid_.scan_min_range));
        if (curve_t_ > kWindowS) {
          axis_x_scan_->setRange(curve_t_ - kWindowS, curve_t_);
        }
        refreshAxisY(scan_series_, axis_y_scan_, 0.2);
      }
    }
  }

  if (image_ok && last_valid_.image) {
    showImage(last_valid_.image);
  }

  const double dt = elapsed_s_ - fps_last_t_;
  if (dt >= kFpsWindowS) {
    const std::uint64_t delta = bridge_.imageCount() - fps_last_count_;
    image_fps_ = static_cast<double>(delta) / dt;
    fps_last_count_ = bridge_.imageCount();
    const std::uint64_t dropped = bridge_.dropped();
    dropped_rate_ = static_cast<double>(dropped - dropped_last_) / dt;
    dropped_last_ = dropped;
    fps_last_t_ = elapsed_s_;
    setTextIfChanged(
        image_fps_label_,
        QString("image fps: %1  (size: %2x%3)")
            .arg(image_fps_, 0, 'f', 1)
            .arg(last_valid_.image ? static_cast<int>(last_valid_.image->width) : 0)
            .arg(last_valid_.image ? static_cast<int>(last_valid_.image->height) : 0));
  }

  const std::uint64_t dropped = bridge_.dropped();
  const int timeout_ms = bridge_.statusTimeoutMs();
  setTextIfChanged(
      detail_label_,
      QString("odom_x: %1%2 m | scan_min: %3%4 m | dropped: %5 (+%6/s) | threshold: %7 ms")
          .arg(last_valid_.odom_x, 0, 'f', 2)
          .arg(odom_ok ? "" : " (stale)")
          .arg(last_valid_.scan_min_range, 0, 'f', 2)
          .arg(scan_ok ? "" : " (stale)")
          .arg(dropped)
          .arg(dropped_rate_, 0, 'f', 0)
          .arg(timeout_ms));

  // D6 统计面板：1 秒刷新一次，压测时可直接读跳过率/队列积压。
  if (elapsed_s_ - perf_last_t_ >= kFpsWindowS) {
    setTextIfChanged(
        perf_label_,
        QString("ui: set %1 / skip %2 | img: scale %3 / skip %4 | ring %5/%6")
            .arg(text_set_count_)
            .arg(text_skip_count_)
            .arg(image_scale_count_)
            .arg(image_scale_skip_count_)
            .arg(bridge_.queueSize())
            .arg(bridge_.queueCapacity()));
    perf_last_t_ = elapsed_s_;
  }

  refreshStatus();
  refreshPlaybackUi();
  ++tick_count_;
}
