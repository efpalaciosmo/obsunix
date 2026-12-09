#include "obsunix/devices/video_convert.hpp"

#include <algorithm>
#include <utility>

#ifdef OBSUNIX_DEVICES_HAVE_TURBOJPEG
#include <turbojpeg.h>
#endif

namespace obsunix::devices {
namespace {

inline std::uint8_t clamp8(int v) { return static_cast<std::uint8_t>(std::clamp(v, 0, 255)); }

// One pixel; (y, u, v) already offset: c = Y-16, d = U-128, e = V-128.
inline void put(std::uint8_t* px, int c, int d, int e) {
  px[0] = clamp8((298 * c + 516 * d + 128) >> 8);                // B
  px[1] = clamp8((298 * c - 100 * d - 208 * e + 128) >> 8);      // G
  px[2] = clamp8((298 * c + 409 * e + 128) >> 8);                // R
  px[3] = 0xFF;
}

}  // namespace

void yuy2_to_bgra(const std::uint8_t* src, std::size_t src_stride, std::uint32_t width,
                  std::uint32_t height, std::uint8_t* dst, std::size_t dst_stride) {
  for (std::uint32_t row = 0; row < height; ++row) {
    const std::uint8_t* in = src + row * src_stride;
    std::uint8_t* out = dst + row * dst_stride;
    for (std::uint32_t x = 0; x < width; x += 2) {
      const int d = in[1] - 128, e = in[3] - 128;
      put(out, in[0] - 16, d, e);
      if (x + 1 < width) put(out + 4, in[2] - 16, d, e);
      in += 4;
      out += 8;
    }
  }
}

void nv12_to_bgra(const std::uint8_t* y, std::size_t y_stride, const std::uint8_t* uv,
                  std::size_t uv_stride, std::uint32_t width, std::uint32_t height,
                  std::uint8_t* dst, std::size_t dst_stride) {
  for (std::uint32_t row = 0; row < height; ++row) {
    const std::uint8_t* luma = y + row * y_stride;
    const std::uint8_t* chroma = uv + (row / 2) * uv_stride;
    std::uint8_t* out = dst + row * dst_stride;
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::uint8_t* c = chroma + (x & ~1u);
      put(out + x * 4, luma[x] - 16, c[0] - 128, c[1] - 128);
    }
  }
}

void flip_horizontal_4bpp(std::uint8_t* pixels, std::size_t stride, std::uint32_t width,
                          std::uint32_t height) {
  for (std::uint32_t row = 0; row < height; ++row) {
    auto* left = pixels + row * stride;
    auto* right = left + (std::size_t{width} - 1) * 4;
    for (; left < right; left += 4, right -= 4) {
      for (int k = 0; k < 4; ++k) std::swap(left[k], right[k]);
    }
  }
}

#ifdef OBSUNIX_DEVICES_HAVE_TURBOJPEG
namespace {

class TurboDecoder final : public MjpegDecoder {
 public:
  TurboDecoder() : handle_(tj3Init(TJINIT_DECOMPRESS)) {}
  ~TurboDecoder() override {
    if (handle_) tj3Destroy(handle_);
  }
  bool ok() const { return handle_ != nullptr; }

  bool decode(const std::uint8_t* data, std::size_t size, std::vector<std::byte>& out,
              std::uint32_t& width, std::uint32_t& height) override {
    if (!handle_ || size == 0) return false;
    if (failed(tj3DecompressHeader(handle_, data, size))) return false;
    const int w = tj3Get(handle_, TJPARAM_JPEGWIDTH);
    const int h = tj3Get(handle_, TJPARAM_JPEGHEIGHT);
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return false;
    out.resize(std::size_t{static_cast<unsigned>(w)} * static_cast<unsigned>(h) * 4);
    if (failed(tj3Decompress8(handle_, data, size, reinterpret_cast<unsigned char*>(out.data()),
                              w * 4, TJPF_BGRA))) {
      return false;
    }
    width = static_cast<std::uint32_t>(w);
    height = static_cast<std::uint32_t>(h);
    return true;
  }

 private:
  // TurboJPEG returns -1 for a warning too, with the image fully decoded.
  // Webcams routinely append padding after the last marker, which is only a
  // warning; a frame is bad only on a real error.
  bool failed(int rc) const { return rc != 0 && tj3GetErrorCode(handle_) != TJERR_WARNING; }

  tjhandle handle_;
};

}  // namespace

std::unique_ptr<MjpegDecoder> make_mjpeg_decoder() {
  auto d = std::make_unique<TurboDecoder>();
  if (!d->ok()) return nullptr;
  return d;
}
#else
std::unique_ptr<MjpegDecoder> make_mjpeg_decoder() { return nullptr; }
#endif

}  // namespace obsunix::devices
