cmake_minimum_required(VERSION 3.8)
project(executor_lab)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(std_msgs REQUIRED)

add_executable(thread_probe src/thread_probe.cpp)
ament_target_dependencies(thread_probe rclcpp std_msgs)

install(TARGETS thread_probe DESTINATION lib/${PROJECT_NAME})

ament_package()