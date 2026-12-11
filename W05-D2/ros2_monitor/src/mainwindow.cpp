#include "mainwindow.h"

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  auto* central = new QWidget(this);
  auto* layout = new QVBoxLayout(central);

  label_ = new QLabel("waiting for /chatter ...", central);
  drops_label_ = new QLabel("dropped: 0", central);
  auto* quit_button = new QPushButton("quit", central);

  layout->addWidget(label_);
  layout->addWidget(drops_label_);
  layout->addWidget(quit_button);
  setCentralWidget(central);
  setWindowTitle("ROS2 Monitor Skeleton");

  connect(quit_button, &QPushButton::clicked, this, &QWidget::close);
  connect(&timer_, &QTimer::timeout, this, &MainWindow::onTimeout);

  bridge_.start();
  timer_.start(33);  // ~30 Hz UI 刷新
}

void MainWindow::closeEvent(QCloseEvent* event) {
  timer_.stop();
  bridge_.stop();  // 先停写端并 join，再关窗（design.md 第 5 节）
  QMainWindow::closeEvent(event);
}

void MainWindow::onTimeout() {
  // 把队列取空，只画最后一帧（design.md 第 3.4 节）
  std::string latest;
  bool any = false;
  while (bridge_.take(latest)) {
    any = true;
  }
  if (any) {
    updateLabel(latest);
  }
  ++tick_count_;
  if (tick_count_ % 30 == 0) {
    drops_label_->setText(
        QString("dropped: %1").arg(bridge_.dropped()));
  }
}

void MainWindow::updateLabel(const std::string& value) {
  label_->setText(QString::fromStdString(value));
}
