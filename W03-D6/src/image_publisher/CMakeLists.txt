cmake_minimum_required(VERSION 3.8)
project(image_publisher)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(rcl_interfaces REQUIRED)

add_executable(image_frame_publisher src/image_frame_publisher.cpp)
ament_target_dependencies(image_frame_publisher rclcpp sensor_msgs rcl_interfaces)

install(TARGETS
  image_frame_publisher
  DESTINATION lib/${PROJECT_NAME}
)

ament_package()