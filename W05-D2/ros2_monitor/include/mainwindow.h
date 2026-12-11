#pragma once

#include <QCloseEvent>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include "ros_bridge.hpp"

#include <string>

class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  explicit MainWindow(QWidget* parent = nullptr);

 protected:
  void closeEvent(QCloseEvent* event) override;

 private slots:
  void onTimeout();

 private:
  void updateLabel(const std::string& value);

  RosBridge bridge_;
  QTimer timer_;
  QLabel* label_{nullptr};
  QLabel* drops_label_{nullptr};
  int tick_count_{0};
};
