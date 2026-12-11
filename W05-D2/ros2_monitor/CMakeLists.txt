cmake_minimum_required(VERSION 3.8)
project(ros2_monitor)

# C++17：Qt 6 最低要求 C++17，ROS 2 Humble 默认 C++14，这里统一到 17。
if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# ROS 2 依赖
find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(std_msgs REQUIRED)

# Qt 元对象系统：Q_OBJECT 头必须开 AUTOMOC，否则链接期 vtable 未定义。
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)

# Qt5 / Qt6 二选一：NAMES 按顺序找，只找一个版本，用版本变量链接。
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets)

# 带 Q_OBJECT 的头文件必须列进 target 源文件，AUTOMOC 才会扫描它。
add_executable(qt_monitor
  src/main.cpp
  src/mainwindow.cpp
  include/mainwindow.h
  include/ros_bridge.hpp
)

target_include_directories(qt_monitor PRIVATE include)
ament_target_dependencies(qt_monitor rclcpp std_msgs)
target_link_libraries(qt_monitor Qt${QT_VERSION_MAJOR}::Widgets)

install(TARGETS qt_monitor DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY include/ DESTINATION include)

ament_package()
