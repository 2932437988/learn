cmake_minimum_required(VERSION 3.8)
project(ros2_monitor)

if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# ROS 2 依赖：D5 新增 rosbag2_interfaces（player 的回放控制服务类型）
find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rcl_interfaces REQUIRED)
find_package(std_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(rosbag2_interfaces REQUIRED)

# Qt 元对象系统
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)

# Qt5 / Qt6 兼容：两个版本都要 Widgets + Charts
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Charts)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Charts)

# 带 Q_OBJECT 的头文件必须列进 target 源文件，AUTOMOC 才会扫描它。
add_executable(qt_monitor
  src/main.cpp
  src/mainwindow.cpp
  include/mainwindow.h
  include/telemetry.hpp
)

target_include_directories(qt_monitor PRIVATE include)
ament_target_dependencies(qt_monitor
  rclcpp rcl_interfaces std_msgs nav_msgs sensor_msgs rosbag2_interfaces)
target_link_libraries(qt_monitor Qt${QT_VERSION_MAJOR}::Widgets Qt${QT_VERSION_MAJOR}::Charts)

install(TARGETS qt_monitor DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY include/ DESTINATION include)

ament_package()
