#include "mainwindow.h"

#include <QtCharts/QChart>
#include <QDebug>
#include <QPainter>

#include <algorithm>

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  auto* central = new QWidget(this);
  auto* layout = new QVBoxLayout(central);

  // ---- 位姿曲线：odom_x ----
  odom_series_ = new QtCharts::QLineSeries(this);
  odom_series_->setName("odom_x [m]");
  // QChart 继承 QGraphicsItem（parent 必须是 QGraphicsItem*，不是 QWidget*），
  // 所以这里用无参构造；所有权交给下面的 QChartView，不要传 this。
  auto* odom_chart = new QtCharts::QChart();
  odom_chart->setTitle("/odom position x");
  odom_chart->addSeries(odom_series_);

  axis_x_odom_ = new QtCharts::QValueAxis(this);
  axis_x_odom_->setTitleText("time [s]");
  axis_x_odom_->setRange(0.0, 10.0);
  axis_y_odom_ = new QtCharts::QValueAxis(this);
  axis_y_odom_->setTitleText("x [m]");
  // Y 范围由 refreshAxisY 按窗口内数据自适应，这里不设固定值。
  // setAxisX/setAxisY 在 Qt5.7+ 已 deprecated（Q_DECL_DEPRECATED）。
  // 官方推荐写法：chart->addAxis 交出轴所有权，再 series->attachAxis 建立映射。
  odom_chart->addAxis(axis_x_odom_, Qt::AlignBottom);
  odom_chart->addAxis(axis_y_odom_, Qt::AlignLeft);
  const bool odom_x_ok = odom_series_->attachAxis(axis_x_odom_);
  const bool odom_y_ok = odom_series_->attachAxis(axis_y_odom_);
  if (!odom_x_ok || !odom_y_ok) {
    qWarning() << "odom series failed to attach axes";
  }
  odom_chart->legend()->show();

  auto* odom_view = new QtCharts::QChartView(odom_chart, central);
  odom_view->setRenderHint(QPainter::Antialiasing);
  odom_view->setMinimumHeight(200);

  // ---- 雷达最近距离曲线 ----
  scan_series_ = new QtCharts::QLineSeries(this);
  scan_series_->setName("scan_min [m]");
  auto* scan_chart = new QtCharts::QChart();
  scan_chart->setTitle("/scan nearest range");
  scan_chart->addSeries(scan_series_);

  axis_y_scan_ = new QtCharts::QValueAxis(this);
  axis_y_scan_->setTitleText("range [m]");
  // Y 范围同样自适应。
  axis_x_scan_ = new QtCharts::QValueAxis(this);
  axis_x_scan_->setTitleText("time [s]");
  axis_x_scan_->setRange(0.0, 10.0);
  scan_chart->addAxis(axis_x_scan_, Qt::AlignBottom);
  scan_chart->addAxis(axis_y_scan_, Qt::AlignLeft);
  const bool scan_x_ok = scan_series_->attachAxis(axis_x_scan_);
  const bool scan_y_ok = scan_series_->attachAxis(axis_y_scan_);
  if (!scan_x_ok || !scan_y_ok) {
    qWarning() << "scan series failed to attach axes";
  }
  scan_chart->legend()->show();

  auto* scan_view = new QtCharts::QChartView(scan_chart, central);
  scan_view->setRenderHint(QPainter::Antialiasing);
  scan_view->setMinimumHeight(200);

  status_label_ = new QLabel("STATUS: waiting ...", central);
  detail_label_ = new QLabel("odom: -  scan: -  dropped: 0", central);
  auto* quit_button = new QPushButton("quit", central);

  // 状态/明细放在最上方：断连告警必须一眼可见，不能被两条曲线挤出可视区。
  // 两个 chart 各设 minimumHeight，窗口太矮时优先压缩它们而不是藏掉状态栏。
  layout->addWidget(status_label_);
  layout->addWidget(detail_label_);
  layout->addWidget(odom_view);
  layout->addWidget(scan_view);
  layout->addWidget(quit_button);
  setCentralWidget(central);
  setWindowTitle("ROS2 Monitor - Realtime Charts");
  resize(800, 760);

  connect(quit_button, &QPushButton::clicked, this, &QWidget::close);
  connect(&timer_, &QTimer::timeout, this, &MainWindow::onTimeout);

  bridge_.start();
  timer_.start(33);  // ~30Hz UI 刷新：数据 100Hz 到达也不加快 UI
}

void MainWindow::closeEvent(QCloseEvent* event) {
  timer_.stop();
  bridge_.stop();  // 先停写端并 join，再关窗
  QMainWindow::closeEvent(event);
}

void MainWindow::appendPoint(QtCharts::QLineSeries* series, double x, double y) {
  series->append(x, y);
  // 定长滚动窗口：超过上限删最旧点，内存不随时间增长（D1 第 3 节）。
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

void MainWindow::refreshStatus() {
  const bool odom_ok = bridge_.odomAlive(std::chrono::milliseconds(kTimeoutMs));
  const bool scan_ok = bridge_.scanAlive(std::chrono::milliseconds(kTimeoutMs));

  if (odom_ok && scan_ok) {
    status_label_->setText("STATUS: OK (both topics alive)");
    status_label_->setStyleSheet("QLabel { color: green; }");
  } else {
    QString lost;
    if (!odom_ok) {
      lost += "/odom ";
    }
    if (!scan_ok) {
      lost += "/scan ";
    }
    status_label_->setText(QString("STATUS: STALE - no data: %1").arg(lost));
    status_label_->setStyleSheet("QLabel { color: red; font-weight: bold; }");
  }
}

void MainWindow::onTimeout() {
  // 把队列取空，每一帧都进曲线；这是 100Hz 数据 + 30Hz UI 的限流点。
  TelemetrySnapshot snap;
  bool any = false;
  TelemetrySnapshot last;
  while (bridge_.take(snap)) {
    last = snap;
    any = true;
  }

  elapsed_s_ += 0.033;
  if (elapsed_s_ > 10.0) {
    // X 轴跟随滚动：两个 chart 各自的 X 轴都要更新。
    axis_x_odom_->setRange(elapsed_s_ - 10.0, elapsed_s_);
    axis_x_scan_->setRange(elapsed_s_ - 10.0, elapsed_s_);
  }

  if (any) {
    appendPoint(odom_series_, elapsed_s_, last.odom_x);
    appendPoint(scan_series_, elapsed_s_, static_cast<double>(last.scan_min_range));
    // Y 轴自适应：x=0.2*t 无界增长，固定 -1~10 会把曲线顶出画布。
    refreshAxisY(odom_series_, axis_y_odom_, 0.5);
    refreshAxisY(scan_series_, axis_y_scan_, 0.2);
    detail_label_->setText(
        QString("odom_x: %1 m | vel_x: %2 m/s | scan_min: %3 m | ranges: %4 | dropped: %5")
            .arg(last.odom_x, 0, 'f', 2)
            .arg(last.vel_x, 0, 'f', 2)
            .arg(last.scan_min_range, 0, 'f', 2)
            .arg(last.scan_readings)
            .arg(bridge_.dropped()));
  }

  refreshStatus();
  ++tick_count_;
}
