cmake_minimum_required(VERSION 3.8)
project(tf2_lab)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(tf2_ros REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(tf2 REQUIRED)
find_package(tf2_geometry_msgs REQUIRED)

add_executable(static_tf2_broadcaster src/static_tf2_broadcaster.cpp)
ament_target_dependencies(static_tf2_broadcaster rclcpp tf2_ros geometry_msgs tf2)

add_executable(dynamic_tf2_broadcaster src/dynamic_tf2_broadcaster.cpp)
ament_target_dependencies(dynamic_tf2_broadcaster rclcpp tf2_ros geometry_msgs tf2)

add_executable(tf2_listener src/tf2_listener.cpp)
ament_target_dependencies(tf2_listener rclcpp tf2_ros geometry_msgs tf2 tf2_geometry_msgs)

install(TARGETS
  static_tf2_broadcaster
  dynamic_tf2_broadcaster
  tf2_listener
  DESTINATION lib/${PROJECT_NAME}
)

install(DIRECTORY launch/
  DESTINATION share/${PROJECT_NAME}/launch
)

if(BUILD_TESTING)
  find_package(ament_lint_auto REQUIRED)
  ament_lint_auto_find_test_dependencies()
endif()

ament_package()