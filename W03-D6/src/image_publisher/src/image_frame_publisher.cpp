#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "rcl_interfaces/msg/set_parameters_result.hpp"
#include "sensor_msgs/msg/image.hpp"
#include "sensor_msgs/image_encodings.hpp"

using namespace std::chrono_literals;

class ImageFramePublisher : public rclcpp::Node
{
public:
  ImageFramePublisher()
  : rclcpp::Node("image_frame_publisher")
  {
    width_ = this->declare_parameter<int>("width", 320);
    height_ = this->declare_parameter<int>("height", 240);
    fps_ = this->declare_parameter<int>("fps", 30);
    encoding_ = this->declare_parameter<std::string>("encoding", std::string("rgb8"));

    if (!enc_supported(encoding_)) {
      throw std::invalid_argument("unsupported encoding: " + encoding_);
    }

    pub_ = this->create_publisher<sensor_msgs::msg::Image>(
      "image_frames", rclcpp::SensorDataQoS());

    timer_ = this->create_wall_timer(
      std::chrono::nanoseconds(1000000000 / fps_),
      [this]() {this->publish_frame();});

    cb_handle_ = this->add_on_set_parameters_callback(
      [this](const std::vector<rclcpp::Parameter> & ps)
      {
        rcl_interfaces::msg::SetParametersResult r;
        r.successful = true;
        for (const auto & p : ps) {
          const std::string n = p.get_name();
          if (n == "fps") {
            if (p.get_type() != rclcpp::ParameterType::PARAMETER_INTEGER ||
              p.as_int() < 1 || p.as_int() > 100)
            {
              r.successful = false;
              r.reason = "fps must be integer in [1, 100]";
              return r;
            }
            fps_ = p.as_int();
            timer_->cancel();
            timer_ = this->create_wall_timer(
              std::chrono::nanoseconds(1000000000 / fps_),
              [this]() {this->publish_frame();});
          } else if (n == "width" || n == "height") {
            if (p.get_type() != rclcpp::ParameterType::PARAMETER_INTEGER ||
              p.as_int() < 16 || p.as_int() > 1920)
            {
              r.successful = false;
              r.reason = "width/height must be integer in [16, 1920]";
              return r;
            }
            if (n == "width") {width_ = p.as_int();} else {height_ = p.as_int();}
          } else if (n == "encoding") {
            if (p.get_type() != rclcpp::ParameterType::PARAMETER_STRING ||
              !enc_supported(p.as_string()))
            {
              r.successful = false;
              r.reason = "encoding must be mono8/rgb8/bgr8/rgba8/bgra8";
              return r;
            }
            encoding_ = p.as_string();
          }
        }
        return r;
      });

    RCLCPP_INFO(get_logger(),
      "ready: %dx%d %s fps=%d bytes/frame=%u topic=/image_frames",
      width_, height_, encoding_.c_str(), fps_, frame_bytes());
  }

private:
  static bool enc_supported(const std::string & e)
  {
    return e == sensor_msgs::image_encodings::MONO8 ||
           e == sensor_msgs::image_encodings::RGB8 ||
           e == sensor_msgs::image_encodings::BGR8 ||
           e == sensor_msgs::image_encodings::RGBA8 ||
           e == sensor_msgs::image_encodings::BGRA8;
  }

  int channels() const
  {
    if (encoding_ == sensor_msgs::image_encodings::MONO8) {return 1;}
    if (encoding_ == sensor_msgs::image_encodings::RGBA8 ||
      encoding_ == sensor_msgs::image_encodings::BGRA8)
    {
      return 4;
    }
    return 3;
  }

  uint32_t frame_bytes() const
  {
    return static_cast<uint32_t>(width_) * static_cast<uint32_t>(height_) *
           static_cast<uint32_t>(channels());
  }

  void publish_frame()
  {
    sensor_msgs::msg::Image msg;
    msg.header.stamp = this->now();
    msg.header.frame_id = "camera_optical_frame";
    msg.height = static_cast<uint32_t>(height_);
    msg.width = static_cast<uint32_t>(width_);
    msg.encoding = encoding_;
    msg.is_bigendian = 0;
    msg.step = static_cast<uint32_t>(width_) * static_cast<uint32_t>(channels());
    msg.data.resize(frame_bytes(), 0);

    pub_->publish(msg);

    ++frame_count_;
    auto now = std::chrono::steady_clock::now();
    double sec = std::chrono::duration<double>(now - stat_start_).count();
    if (sec >= 2.0) {
      RCLCPP_INFO(get_logger(),
        "pub_hz=%.2f target=%d frames=%ld bytes/frame=%u",
        frame_count_ / sec, fps_, frame_count_, frame_bytes());
      frame_count_ = 0;
      stat_start_ = now;
    }
  }

  rclcpp::Publisher<sensor_msgs::msg::Image>::SharedPtr pub_;
  rclcpp::TimerBase::SharedPtr timer_;
  rclcpp::node_interfaces::OnSetParametersCallbackHandle::SharedPtr cb_handle_;
  int width_ {320};
  int height_{240};
  int fps_ {30};
  std::string encoding_{"rgb8"};
  long frame_count_ {0};
  std::chrono::steady_clock::time_point stat_start_{std::chrono::steady_clock::now()};
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<ImageFramePublisher>());
  rclcpp::shutdown();
  return 0;
}