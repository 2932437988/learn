cmake_minimum_required(VERSION 3.8)
project(dds_bench)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(sensor_msgs REQUIRED)

add_executable(dds_bench src/dds_bench.cpp)
target_include_directories(dds_bench PRIVATE include)
ament_target_dependencies(dds_bench rclcpp sensor_msgs)
target_compile_features(dds_bench PUBLIC cxx_std_17)

install(TARGETS dds_bench DESTINATION lib/${PROJECT_NAME})
ament_package()