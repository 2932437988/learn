#pragma once
// W09-D2 三组对照基准实验共用帧结构、载荷生成与序列化/反序列化（零外部依赖，C++17）
// 口径：对齐 W09-D1 protocol.md v1.0 §1.1 / §1.2
//   serialization=off：build_raw 写 32B 帧头 + 像素，t_pub 在 publish 前紧邻取，t_sub 在 take 后紧邻取
//   serialization=on ：serialize 在 t_pub 之后执行，deserialize 在 t_sub 之前执行；两组线格式字节数完全相同
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace w09 {

inline constexpr std::uint32_t kWidth = 1280;
inline constexpr std::uint32_t kHeight = 720;
inline constexpr std::uint32_t kChannels = 3;
inline constexpr std::uint64_t kPixelBytes =
    static_cast<std::uint64_t>(kWidth) * kHeight * kChannels;  // 2764800 B = 2.76 MB (十进制)
inline constexpr std::uint32_t kFpsHint = 30;

struct FrameHeader {
  std::uint64_t t_pub_ns{0};    // 协议 §1.1：steady_clock 打点，写在线格式前 8 字节
  std::uint64_t seq{0};         // 帧序号，从 0 连续递增
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t channels{0};
  std::uint32_t pixel_bytes{0}; // 恒等于 kPixelBytes
  std::uint32_t crc32{0};       // off 组为 0；on 组为线上像素的 FNV-1a 校验
  std::uint32_t reserved{0};    // 保持 40 字节对齐（8 的倍数）
};
static_assert(sizeof(FrameHeader) == 40, "FrameHeader must be 40 bytes");
static_assert(std::is_trivially_copyable<FrameHeader>::value, "FrameHeader must be trivially copyable");

inline constexpr std::uint64_t kFrameHeaderBytes = sizeof(FrameHeader);
inline constexpr std::uint64_t kWireBytes = kFrameHeaderBytes + kPixelBytes;  // 2764840 B

inline std::uint64_t now_ns() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
}

// 确定性像素图案（与 W08-D6 benchmark.cpp 同公式），便于三组做逐字节完整性核对
inline void fill_pixels(std::uint8_t* p, std::uint64_t n, std::uint64_t seq) noexcept {
  for (std::uint64_t i = 0; i < n; ++i) {
    p[i] = static_cast<std::uint8_t>((seq * 131 + i * 17 + 7) & 0x7f);
  }
}

inline bool check_pixels(const std::uint8_t* p, std::uint64_t n, std::uint64_t seq) noexcept {
  for (std::uint64_t i = 0; i < n; ++i) {
    if (p[i] != static_cast<std::uint8_t>((seq * 131 + i * 17 + 7) & 0x7f)) return false;
  }
  return true;
}

inline std::uint32_t fnv1a(const std::uint8_t* p, std::uint64_t n) noexcept {
  std::uint32_t h = 2166136261u;
  for (std::uint64_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 16777619u;
  }
  return h;
}

// 由 seq 与行号派生可逆掩码，保证 on 组序列化有真实逐字节 CPU 工作且无需额外线格式字节
inline std::uint8_t row_mask(std::uint64_t seq, std::uint32_t row) noexcept {
  return static_cast<std::uint8_t>((seq * 131 + row * 17 + 7) & 0xff);
}

inline FrameHeader make_header(std::uint64_t t_pub_ns, std::uint64_t seq) noexcept {
  FrameHeader h{};
  h.t_pub_ns = t_pub_ns;
  h.seq = seq;
  h.width = kWidth;
  h.height = kHeight;
  h.channels = kChannels;
  h.pixel_bytes = kPixelBytes;
  h.crc32 = 0;
  h.reserved = 0;
  return h;
}

// serialization=off：不做任何像素变换，仅拼帧头 + 像素（线格式 kWireBytes）
inline void build_raw(const FrameHeader& h, const std::uint8_t* pixels,
                      std::uint8_t* out) noexcept {
  std::memcpy(out, &h, sizeof(h));
  std::memcpy(out + sizeof(h), pixels, kPixelBytes);
}

// serialization=on：逐行 XOR 掩码 + FNV-1a 校验，线格式仍为 kWireBytes
// 调用点必须在 t_pub 之后、publish 之前；返回 crc32 供调试
inline std::uint32_t serialize(const FrameHeader& h, const std::uint8_t* pixels,
                               std::uint8_t* out) noexcept {
  std::memcpy(out, &h, sizeof(h));
  std::uint8_t* dst = out + sizeof(h);
  const std::uint32_t row_bytes = kWidth * kChannels;
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    const std::uint8_t m = row_mask(h.seq, row);
    const std::uint8_t* src = pixels + static_cast<std::uint64_t>(row) * row_bytes;
    std::uint8_t* d = dst + static_cast<std::uint64_t>(row) * row_bytes;
    for (std::uint32_t i = 0; i < row_bytes; ++i) {
      d[i] = static_cast<std::uint8_t>(src[i] ^ m ^ static_cast<std::uint8_t>(i & 0xff));
    }
  }
  const std::uint32_t crc = fnv1a(dst, kPixelBytes);
  std::memcpy(out + offsetof(FrameHeader, crc32), &crc, sizeof(crc));
  return crc;
}

// serialization=on 的逆过程：先验 crc32，再逆掩码还原像素；返回 false 表示数据损坏或头字段不符
inline bool deserialize(const std::uint8_t* in, std::uint64_t in_size,
                        FrameHeader* h, std::uint8_t* pixels) noexcept {
  if (in_size != kWireBytes || h == nullptr || pixels == nullptr) return false;
  FrameHeader got{};
  std::memcpy(&got, in, sizeof(got));
  if (got.width != kWidth || got.height != kHeight || got.channels != kChannels ||
      got.pixel_bytes != kPixelBytes || got.reserved != 0) {
    return false;
  }
  const std::uint8_t* src = in + sizeof(got);
  const std::uint32_t crc = fnv1a(src, kPixelBytes);
  if (crc != got.crc32) return false;
  const std::uint32_t row_bytes = kWidth * kChannels;
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    const std::uint8_t m = row_mask(got.seq, row);
    const std::uint8_t* s = src + static_cast<std::uint64_t>(row) * row_bytes;
    std::uint8_t* d = pixels + static_cast<std::uint64_t>(row) * row_bytes;
    for (std::uint32_t i = 0; i < row_bytes; ++i) {
      d[i] = static_cast<std::uint8_t>(s[i] ^ m ^ static_cast<std::uint8_t>(i & 0xff));
    }
  }
  *h = got;
  return true;
}

}  // namespace w09