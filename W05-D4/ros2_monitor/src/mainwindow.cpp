#include "mainwindow.h"

#include <QtCharts/QChart>
#include <QDebug>
#include <QFont>   // setLabelsFont/setTitleFont 需要 QFont 完整定义
#include <QImage>
#include <QtGlobal>   // qOverload 在 Qt5 的 qglobal.h（无独立 QOverload 头），Qt6 亦兼容
#include <QPixmap>
#include <QPainter>

#include <algorithm>
#include <chrono>   // statusTimeoutMs() 转 milliseconds 用，显式声明不靠间接包含

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  auto* central = new QWidget(this);
  auto* layout = new QVBoxLayout(central);
  layout->setContentsMargins(9, 9, 9, 9);  // 四边留白，控件不贴窗口边
  layout->setSpacing(6);

  // ---- 状态与控制打包成一个带边框的分组：一眼看出这块是「面板」 ----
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
  status_layout->addWidget(status_label_);
  status_layout->addWidget(qos_label_);
  status_layout->addWidget(detail_label_);
  status_layout->addWidget(image_fps_label_);

  // ---- 参数行：标签 + 定宽输入框 + 弹性空白 + quit（不再让输入框拉满、quit 独占一行）----
  auto* param_row = new QHBoxLayout();
  param_row->addWidget(new QLabel("status_timeout_ms:", status_group));
  timeout_spin_ = new QSpinBox(status_group);
  timeout_spin_->setRange(100, 5000);
  timeout_spin_->setSingleStep(100);
  timeout_spin_->setValue(RosBridge::kDefaultTimeoutMs);
  timeout_spin_->setFixedWidth(80);  // 固定宽度，不随窗口拉伸
  param_row->addWidget(timeout_spin_);
  param_row->addStretch(1);          // 吃掉剩余空间，把 quit 顶到最右
  auto* quit_button = new QPushButton("quit", status_group);
  param_row->addWidget(quit_button);
  status_layout->addLayout(param_row);
  layout->addWidget(status_group);

  // ---- 图像显示：灰底 + 边框，白边变成明确的「显示区」而不是一片空白 ----
  image_label_ = new QLabel("no image yet", central);
  image_label_->setAlignment(Qt::AlignCenter);
  image_label_->setMinimumHeight(240);
  image_label_->setScaledContents(false);  // 由我们显式 scaled，保持宽高比
  image_label_->setStyleSheet(
      "QLabel { border: 1px solid #c8c8c8; border-radius: 4px;"
      " background: #f0f0f0; color: #808080; }");
  layout->addWidget(image_label_, 2);      // stretch=2：窗口变高时优先给图像

  // ---- 两条曲线并排成一行：各有独立横纵轴，不再上下堆叠挤窄 ----
  auto* charts_row = new QHBoxLayout();

  // ---- 位姿曲线：odom_x ----
  odom_series_ = new QtCharts::QLineSeries(this);
  odom_series_->setName("odom_x [m]");
  // QChart 继承 QGraphicsItem，parent 必须是 QGraphicsItem*，用无参构造，所有权交 QChartView。
  // 存成成员：断连时把标题改成 "[STALE]"，让"曲线停住"不再被误读成程序卡死。
  odom_chart_ = new QtCharts::QChart();
  odom_chart_->setTitle("/odom position x");
  odom_chart_->addSeries(odom_series_);
  axis_x_odom_ = new QtCharts::QValueAxis(this);
  axis_x_odom_->setTitleText("time [s]");
  axis_x_odom_->setRange(0.0, 10.0);
  axis_x_odom_->setLabelFormat("%.0f");  // 整数秒标签，避免 3.45 这种宽标签挤在一起
  axis_x_odom_->setTickCount(6);         // 10 秒窗口每 2 秒一格，比默认 5 格更疏朗
  axis_y_odom_ = new QtCharts::QValueAxis(this);
  axis_y_odom_->setTitleText("x [m]");
  // Y 范围由 refreshAxisY 自适应。setAxisX/Y 在 Qt5.7+ deprecated，
  // 官方写法：addAxis 交出轴所有权 + attachAxis 建立映射。
  odom_chart_->addAxis(axis_x_odom_, Qt::AlignBottom);
  odom_chart_->addAxis(axis_y_odom_, Qt::AlignLeft);
  const bool odom_x_ok = odom_series_->attachAxis(axis_x_odom_);
  const bool odom_y_ok = odom_series_->attachAxis(axis_y_odom_);
  if (!odom_x_ok || !odom_y_ok) {
    qWarning() << "odom series failed to attach axes";
  }
  odom_chart_->legend()->hide();  // 单条曲线，图例只是重复标题，却挤占横轴空间
  odom_chart_->setTitleFont(QFont("sans-serif", 11));
  // 放大刻度与轴标题字号，半宽图表里也能看清（QAbstractAxis API，Qt5/6 通用）。
  axis_x_odom_->setLabelsFont(QFont("sans-serif", 10));
  axis_x_odom_->setTitleFont(QFont("sans-serif", 10));
  axis_y_odom_->setLabelsFont(QFont("sans-serif", 10));
  axis_y_odom_->setTitleFont(QFont("sans-serif", 10));
  auto* odom_view = new QtCharts::QChartView(odom_chart_, central);
  odom_view->setRenderHint(QPainter::Antialiasing);
  odom_view->setMinimumHeight(200);
  charts_row->addWidget(odom_view, 1);

  // ---- 雷达最近距离曲线 ----
  scan_series_ = new QtCharts::QLineSeries(this);
  scan_series_->setName("scan_min [m]");
  scan_chart_ = new QtCharts::QChart();
  scan_chart_->setTitle("/scan nearest range");
  scan_chart_->addSeries(scan_series_);
  axis_y_scan_ = new QtCharts::QValueAxis(this);
  axis_y_scan_->setTitleText("range [m]");
  axis_x_scan_ = new QtCharts::QValueAxis(this);
  axis_x_scan_->setTitleText("time [s]");
  axis_x_scan_->setRange(0.0, 10.0);
  axis_x_scan_->setLabelFormat("%.0f");  // 整数秒标签
  axis_x_scan_->setTickCount(6);         // 每 2 秒一格，比默认 5 格更疏朗
  scan_chart_->addAxis(axis_x_scan_, Qt::AlignBottom);
  scan_chart_->addAxis(axis_y_scan_, Qt::AlignLeft);
  const bool scan_x_ok = scan_series_->attachAxis(axis_x_scan_);
  const bool scan_y_ok = scan_series_->attachAxis(axis_y_scan_);
  if (!scan_x_ok || !scan_y_ok) {
    qWarning() << "scan series failed to attach axes";
  }
  scan_chart_->legend()->hide();  // 单条曲线，图例重复标题，隐藏给横轴让位
  scan_chart_->setTitleFont(QFont("sans-serif", 11));
  axis_x_scan_->setLabelsFont(QFont("sans-serif", 10));
  axis_x_scan_->setTitleFont(QFont("sans-serif", 10));
  axis_y_scan_->setLabelsFont(QFont("sans-serif", 10));
  axis_y_scan_->setTitleFont(QFont("sans-serif", 10));
  auto* scan_view = new QtCharts::QChartView(scan_chart_, central);
  scan_view->setRenderHint(QPainter::Antialiasing);
  scan_view->setMinimumHeight(200);
  charts_row->addWidget(scan_view, 1);
  layout->addLayout(charts_row, 1);  // 两图同行、各占一半宽度；图像仍 stretch=2

  setCentralWidget(central);
  setWindowTitle("ROS2 Monitor - Image & Status");
  // 并排后需要更宽的窗口才有余量显示横纵轴刻度；高度可略降。
  resize(1120, 700);

  connect(quit_button, &QPushButton::clicked, this, &QWidget::close);
  connect(&timer_, &QTimer::timeout, this, &MainWindow::onTimeout);
  // QSpinBox::valueChanged 在 Qt5/6 都有 int 与 QString 两个重载，用 qOverload 消歧。
  connect(timeout_spin_, qOverload<int>(&QSpinBox::valueChanged),
          this, &MainWindow::onTimeoutChanged);

  bridge_.start();
  timer_.start(33);  // ~30Hz UI 刷新
}

void MainWindow::closeEvent(QCloseEvent* event) {
  timer_.stop();
  bridge_.stop();  // 先停写端并 join，再关窗
  QMainWindow::closeEvent(event);
}

void MainWindow::onTimeoutChanged(int value_ms) {
  // GUI 线程只写请求值；真正 set_parameter 在 executor 线程执行并经回调校验。
  bridge_.requestTimeoutMs(value_ms);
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

void MainWindow::showImage(const ImageFramePtr& frame) {
  if (!frame || frame->width == 0 || frame->height == 0) {
    return;
  }
  const std::size_t need = static_cast<std::size_t>(frame->step) * frame->height;
  if (frame->data.size() < need) {
    return;
  }

  // encoding -> QImage::Format：步进用 frame->step（含 padding 的整行字节数），
  // 不是 width*3。rgb8/bgr8/mono8 三种格式 Qt5.15 与 Qt6 都有。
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

  // QImage(uchar*...) 只引用 frame->data，不拷贝；本函数返回前 frame 必须存活。
  // QPixmap::fromImage 会把像素拷进 pixmap，之后 QLabel::setPixmap 持有自己的副本，
  // 因此离开本函数后不悬空。
  QImage img(reinterpret_cast<const uchar*>(frame->data.data()),
             static_cast<int>(frame->width),
             static_cast<int>(frame->height),
             static_cast<int>(frame->step),
             fmt);
  if (img.isNull()) {
    return;
  }
  const QPixmap pix = QPixmap::fromImage(
      img.scaled(image_label_->size(), Qt::KeepAspectRatio, Qt::FastTransformation));
  image_label_->setPixmap(pix);
}

void MainWindow::refreshStatus() {
  const auto timeout = std::chrono::milliseconds(bridge_.statusTimeoutMs());
  const bool odom_ok = bridge_.odomAlive(timeout);
  const bool scan_ok = bridge_.scanAlive(timeout);
  const bool image_ok = bridge_.imageAlive(timeout);

  if (odom_ok && scan_ok && image_ok) {
    status_label_->setText("STATUS: OK (odom/scan/image alive)");
    status_label_->setStyleSheet("QLabel { color: green; }");
  } else {
    QString lost;
    if (!odom_ok) lost += "/odom ";
    if (!scan_ok) lost += "/scan ";
    if (!image_ok) lost += "/image_raw ";
    status_label_->setText(QString("STATUS: STALE - no data: %1").arg(lost));
    status_label_->setStyleSheet("QLabel { color: red; font-weight: bold; }");
  }

  // 图表标题也标断连：只在状态翻转时 setTitle，避免每 tick 重绘。
  // 配合 onTimeout() 里冻结的 x 轴，一眼看出"曲线停住是因为断源，不是程序卡了"。
  if (odom_ok != odom_was_online_) {
    odom_chart_->setTitle(odom_ok ? "/odom position x"
                                  : "/odom position x  [STALE]");
    odom_was_online_ = odom_ok;
  }
  if (scan_ok != scan_was_online_) {
    scan_chart_->setTitle(scan_ok ? "/scan nearest range"
                                  : "/scan nearest range  [STALE]");
    scan_was_online_ = scan_ok;
  }
}

void MainWindow::onTimeout() {
  // 墙钟时间：每个 UI tick 都推进，只给帧率/丢帧率的时间窗当分母。
  // 它绝不驱动曲线——否则停源后 x 轴还会自己往前走，造成"数据还在更新"的假象。
  elapsed_s_ += 0.033;

  TelemetrySnapshot snap;
  bool any = false;
  // 队列空时保留上一帧有效值，绝不新建全 0 快照：
  // 停掉 odom/scan 后只剩 image 源，它与 33ms 定时器有节拍差，队列会周期性取空。
  while (bridge_.take(snap)) {
    last_valid_ = snap;
    any = true;
  }

  const auto timeout = std::chrono::milliseconds(bridge_.statusTimeoutMs());
  const bool odom_ok = bridge_.odomAlive(timeout);
  const bool scan_ok = bridge_.scanAlive(timeout);
  const bool image_ok = bridge_.imageAlive(timeout);

  // 数据时间 curve_t_：只有 odom/scan 至少一路还在更新才推进，曲线和 x 轴共用它。
  // 两条曲线源都停后 curve_t_ 冻结：曲线不再拿 last_valid_ 的旧值向右画水平线，
  // x 轴也停在最后有效时刻，彻底消除"轴在走、值不动"的歧义（标题另标 [STALE]）。
  if (any && (odom_ok || scan_ok)) {
    curve_t_ += 0.033;
    if (curve_t_ > 10.0) {
      axis_x_odom_->setRange(curve_t_ - 10.0, curve_t_);
      axis_x_scan_->setRange(curve_t_ - 10.0, curve_t_);
    }
    // 逐通道追加：只停一路时，另一路继续画，断掉的那条停在最后一点不再延长。
    if (odom_ok) {
      appendPoint(odom_series_, curve_t_, last_valid_.odom_x);
      refreshAxisY(odom_series_, axis_y_odom_, 0.5);
    }
    if (scan_ok) {
      appendPoint(scan_series_, curve_t_, static_cast<double>(last_valid_.scan_min_range));
      refreshAxisY(scan_series_, axis_y_scan_, 0.2);
    }
  }

  // 图像与曲线时间解耦：image 还在发就继续显示，不因曲线冻结而停画面。
  if (image_ok && last_valid_.image) {
    showImage(last_valid_.image);
  }

  // 帧率统计：本地到达计数差 / 本地时间差，不用 header.stamp（bag 回放会失真）。
  const double dt = elapsed_s_ - fps_last_t_;
  if (dt >= kFpsWindowS) {
    const std::uint64_t delta = bridge_.imageCount() - fps_last_count_;
    image_fps_ = static_cast<double>(delta) / dt;
    fps_last_count_ = bridge_.imageCount();
    // 丢帧率同理：累计 dropped 只增不减（D3 已验证），取 1 秒窗口的增量才是「率」。
    const std::uint64_t dropped = bridge_.dropped();
    dropped_rate_ = static_cast<double>(dropped - dropped_last_) / dt;
    dropped_last_ = dropped;
    fps_last_t_ = elapsed_s_;
    image_fps_label_->setText(
        QString("image fps: %1  (size: %2x%3)")
            .arg(image_fps_, 0, 'f', 1)
            .arg(last_valid_.image ? static_cast<int>(last_valid_.image->width) : 0)
            .arg(last_valid_.image ? static_cast<int>(last_valid_.image->height) : 0));
  }

  // detail 行给出累计丢帧和每秒增量两个量，和帧率窗口同频刷新。
  const std::uint64_t dropped = bridge_.dropped();
  const int timeout_ms = bridge_.statusTimeoutMs();
  // 数字后带 (stale) 明确标注"这是最后有效值，不是实时值"，和冻结的曲线一致。
  detail_label_->setText(
      QString("odom_x: %1%2 m | scan_min: %3%4 m | dropped: %5 (+%6/s) | threshold: %7 ms")
          .arg(last_valid_.odom_x, 0, 'f', 2)
          .arg(odom_ok ? "" : " (stale)")
          .arg(last_valid_.scan_min_range, 0, 'f', 2)
          .arg(scan_ok ? "" : " (stale)")
          .arg(dropped)
          .arg(dropped_rate_, 0, 'f', 0)
          .arg(timeout_ms));

  refreshStatus();
  ++tick_count_;
}
