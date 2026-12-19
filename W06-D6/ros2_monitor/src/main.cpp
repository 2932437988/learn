#include <QApplication>
#include <QCoreApplication>
#include <QTimer>

#include <cstdio>
#include <string>

#include "rclcpp/rclcpp.hpp"
#include "mainwindow.h"

// D4 自查修复：给 main() 顶层加异常兜底 + 支持 --smoke 无界面自检模式。
// --smoke 供 ASan/TSan 跑一遍用：QT_QPA_PLATFORM=offscreen 下构造窗口、跑几帧就自动退出，
// 这样 sanitizer 能在进程正常退出时输出报告；不传该参数时行为与原来完全一致。
int main(int argc, char* argv[]) {
  int rc = 1;
  try {
    rclcpp::init(argc, argv);

    QApplication app(argc, argv);
    MainWindow window;
    window.show();

    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
      if (std::string(argv[i]) == "--smoke") {
        smoke = true;
        break;
      }
    }
    if (smoke) {
      // 给构造和几个 tick 留时间，再让事件循环退出（offscreen 下画不出东西，但会执行构造/析构路径）。
      QTimer::singleShot(1500, &app, &QCoreApplication::quit);
    }

    rc = app.exec();

    rclcpp::shutdown();
  } catch (const std::exception& e) {
    // 顶层兜底：异常不从 main 逸出，避免 std::terminate 掩盖真正原因。
    fprintf(stderr, "[qt_monitor] fatal: %s\n", e.what());
    if (rclcpp::ok()) {
      rclcpp::shutdown();
    }
    rc = 2;
  }
  return rc;
}
