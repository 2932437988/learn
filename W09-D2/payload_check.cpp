// W09-D2 载荷与口径自检：验证 1280x720 RGB8 帧布局、off/on 两组线格式与校验有效性
// 编译运行（Ubuntu 22.04）：
//   cd ~/yyx/W09-D2 && g++ -std=c++17 -O2 -Wall -Wextra payload_check.cpp -o payload_check
//   ./payload_check
// 判据：RESULT: payload_ok=1 exit=0；raw_ok=1 ser_ok=1 tamper_detected=1；payload_size=2764800
#include "frame_codec.hpp"

#include <cstdio>
#include <vector>

int main() {
  using namespace w09;
  const bool size_ok = (kPixelBytes == 2764800ULL) &&
                       (kFrameHeaderBytes == 40u) &&
                       (kWireBytes == 2764840ULL);

  std::vector<std::uint8_t> pixels(kPixelBytes);
  std::vector<std::uint8_t> raw(kWireBytes);
  std::vector<std::uint8_t> coded(kWireBytes);
  std::vector<std::uint8_t> back(kPixelBytes);

  const std::uint64_t seq = 7;
  const std::uint64_t t_pub = 123456789ULL;
  fill_pixels(pixels.data(), kPixelBytes, seq);
  const FrameHeader h = make_header(t_pub, seq);

  // serialization=off：仅拼帧头 + 像素
  build_raw(h, pixels.data(), raw.data());
  const bool raw_ok =
      (std::memcmp(raw.data(), &h, sizeof(h)) == 0) &&
      (std::memcmp(raw.data() + sizeof(h), pixels.data(), kPixelBytes) == 0);

  // serialization=on：t_pub 之后序列化，反序列化完成后再取 t_sub（此处先验证往返正确性）
  const std::uint32_t crc = serialize(h, pixels.data(), coded.data());
  FrameHeader out{};
  bool ser_ok = false;
  if (crc != 0 && deserialize(coded.data(), kWireBytes, &out, back.data())) {
    ser_ok = (out.t_pub_ns == t_pub) && (out.seq == seq) &&
             (out.width == kWidth) && (out.height == kHeight) &&
             (out.channels == kChannels) && (out.pixel_bytes == kPixelBytes) &&
             (std::memcmp(back.data(), pixels.data(), kPixelBytes) == 0);
  }

  // 篡改线上像素 1 字节，确认 crc32 能检出（证明 on 组校验不是空操作）
  coded[kFrameHeaderBytes + 12345] ^= 0x01;
  FrameHeader bad{};
  const bool tamper_detected = !deserialize(coded.data(), kWireBytes, &bad, back.data());

  const int ok = size_ok && raw_ok && ser_ok && tamper_detected ? 1 : 0;
  std::printf("payload: width=%u height=%u channels=%u pixel_bytes=%llu wire_bytes=%llu\n",
              kWidth, kHeight, kChannels,
              static_cast<unsigned long long>(kPixelBytes),
              static_cast<unsigned long long>(kWireBytes));
  std::printf("RESULT: payload_ok=%d raw_ok=%d ser_ok=%d tamper_detected=%d exit=%d\n",
              ok, raw_ok ? 1 : 0, ser_ok ? 1 : 0, tamper_detected ? 1 : 0, ok ? 0 : 1);
  return ok ? 0 : 1;
}