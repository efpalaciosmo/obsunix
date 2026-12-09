#pragma once

// Conversion of the formats cameras really produce into the BGRA frames the
// media engine takes. PipeWire does not convert video for a client stream, and
// a typical webcam offers raw YUY2 only at small sizes and MJPG at the sizes
// people use, so both are handled here. BT.601 limited range, which is what
// cameras report; alpha is opaque.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace obsunix::devices {

// Packed 4:2:2 (Y0 U Y1 V). `src_stride` and `dst_stride` are bytes per row.
void yuy2_to_bgra(const std::uint8_t* src, std::size_t src_stride, std::uint32_t width,
                  std::uint32_t height, std::uint8_t* dst, std::size_t dst_stride);

// Semi-planar 4:2:0: a Y plane, then interleaved U V at half resolution.
void nv12_to_bgra(const std::uint8_t* y, std::size_t y_stride, const std::uint8_t* uv,
                  std::size_t uv_stride, std::uint32_t width, std::uint32_t height,
                  std::uint8_t* dst, std::size_t dst_stride);

// Mirrors a packed 4-byte-per-pixel image left to right, in place. Some webcams
// deliver a mirrored picture from their firmware; this undoes it.
void flip_horizontal_4bpp(std::uint8_t* pixels, std::size_t stride, std::uint32_t width,
                          std::uint32_t height);

// Decodes Motion-JPEG frames. Not thread-safe: one decoder per stream.
class MjpegDecoder {
 public:
  virtual ~MjpegDecoder() = default;
  // Decodes one JPEG into `out` as tightly packed BGRA and reports its size.
  // False for a corrupt or truncated frame (the caller drops it).
  virtual bool decode(const std::uint8_t* data, std::size_t size, std::vector<std::byte>& out,
                      std::uint32_t& width, std::uint32_t& height) = 0;
};

// Null in a build without libturbojpeg; the camera then offers raw formats only.
std::unique_ptr<MjpegDecoder> make_mjpeg_decoder();

}  // namespace obsunix::devices
