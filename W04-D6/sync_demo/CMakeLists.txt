cmake_minimum_required(VERSION 3.8)
project(sync_demo)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(message_filters REQUIRED)

# 可复用模块是 header-only；两个可执行都从 include/ 找 sync_demo/sync_pair.hpp
add_executable(exact_sync src/exact_sync.cpp)
target_include_directories(exact_sync PRIVATE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
ament_target_dependencies(exact_sync rclcpp sensor_msgs message_filters)

add_executable(approx_sync src/approx_sync.cpp)
target_include_directories(approx_sync PRIVATE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
ament_target_dependencies(approx_sync rclcpp sensor_msgs message_filters)

install(TARGETS
  exact_sync
  approx_sync
  DESTINATION lib/${PROJECT_NAME})

# 阶段 3 的其他包 find_package(sync_demo) 后直接 include 这个头文件
install(DIRECTORY include/
  DESTINATION include)
ament_export_include_directories(include)
ament_export_dependencies(rclcpp sensor_msgs message_filters)

install(PROGRAMS
  scripts/companion_source.py
  DESTINATION lib/${PROJECT_NAME})

install(DIRECTORY launch/
  DESTINATION share/${PROJECT_NAME}/launch)

if(BUILD_TESTING)
  find_package(ament_lint_auto REQUIRED)
  ament_lint_auto_find_test_dependencies()
endif()

ament_package()