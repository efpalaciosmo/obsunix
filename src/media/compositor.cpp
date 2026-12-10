#include "obsunix/media/compositor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace obsunix::media {

namespace {

constexpr std::uint32_t kMaxDimension = 16384;

std::uint32_t even_at_least_two(double v) {
  auto n = static_cast<std::uint32_t>(std::lround(v));
  n &= ~1u;
  return std::max(n, 2u);
}

// Largest rect with the source's aspect that fits in `bounds`, centered.
Rect fit_centered(Size src, Size bounds) {
  const double sx = static_cast<double>(bounds.width) / src.width;
  const double sy = static_cast<double>(bounds.height) / src.height;
  const double s = std::min(sx, sy);
  const auto w = std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::lround(src.width * s)), 1, bounds.width);
  const auto h = std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::lround(src.height * s)), 1, bounds.height);
  return {static_cast<std::int32_t>((bounds.width - w) / 2),
          static_cast<std::int32_t>((bounds.height - h) / 2), w, h};
}

Rect overlay_rect(Size canvas, Size cam) {
  double w = canvas.width * kOverlayWidthFraction;
  double h = w * cam.height / cam.width;
  const double max_h = canvas.height * kOverlayMaxHeightFraction;
  if (h > max_h) {
    h = max_h;
    w = h * cam.width / cam.height;
  }
  const auto ow = std::min(even_at_least_two(w), canvas.width);
  const auto oh = std::min(even_at_least_two(h), canvas.height);
  const auto margin = static_cast<std::int32_t>(std::lround(canvas.width * kOverlayMarginFraction));
  const std::int32_t x = std::max<std::int32_t>(0, static_cast<std::int32_t>(canvas.width) - static_cast<std::int32_t>(ow) - margin);
  const std::int32_t y = std::max<std::int32_t>(0, static_cast<std::int32_t>(canvas.height) - static_cast<std::int32_t>(oh) - margin);
  return {x, y, ow, oh};
}

// ------------------------------------------------------------ scaling ----

// Up to three weighted source positions along one axis (weights sum to 256).
struct Taps {
  std::array<std::int32_t, 3> index{};
  std::array<std::int32_t, 3> weight{};
  int count = 0;
};

std::vector<Taps> make_taps(std::uint32_t src, std::uint32_t dst) {
  std::vector<Taps> out(dst);
  const double scale = static_cast<double>(src) / dst;
  const auto clamp_idx = [&](double v) {
    return std::clamp<std::int32_t>(static_cast<std::int32_t>(v), 0, static_cast<std::int32_t>(src) - 1);
  };
  for (std::uint32_t d = 0; d < dst; ++d) {
    Taps& t = out[d];
    if (scale <= 1.0) {
      // 1:1 or upscale: bilinear between the two nearest source samples.
      const double c = (d + 0.5) * scale - 0.5;
      const double base = std::floor(c);
      const auto frac = static_cast<std::int32_t>(std::lround((c - base) * 256.0));
      t.index[0] = clamp_idx(base);
      t.weight[0] = 256 - frac;
      t.index[1] = clamp_idx(base + 1);
      t.weight[1] = frac;
      t.count = frac == 0 ? 1 : 2;
      if (frac == 0) t.weight[0] = 256;
    } else {
      // Downscale: a few evenly spaced samples inside the covered span.
      const int n = std::min(3, static_cast<int>(std::ceil(scale)));
      for (int k = 0; k < n; ++k) {
        t.index[k] = clamp_idx(std::floor((d + (k + 0.5) / n) * scale));
        t.weight[k] = 256 / n;
      }
      t.weight[0] += 256 - (256 / n) * n;
      t.count = n;
    }
  }
  return out;
}

struct Rgb {
  std::int32_t b, g, r;
};

inline std::uint8_t clamp8(std::int32_t v) {
  return static_cast<std::uint8_t>(std::clamp(v, 0, 255));
}

inline Rgb yuv709(std::int32_t y, std::int32_t u, std::int32_t v) {
  const std::int32_t c = 298 * (y - 16);  // 1.164 * 256
  const std::int32_t d = u - 128;
  const std::int32_t e = v - 128;
  return {static_cast<std::int32_t>(clamp8((c + 541 * d + 128) >> 8)),            // B: 2.112
          static_cast<std::int32_t>(clamp8((c - 55 * d - 136 * e + 128) >> 8)),   // G: 0.213, 0.533
          static_cast<std::int32_t>(clamp8((c + 459 * e + 128) >> 8))};           // R: 1.793
}

template <bool ThreeTaps, typename Fetch>
void blit_taps(const Fetch& fetch, const std::vector<Taps>& xt, const std::vector<Taps>& yt,
               Rect dst, std::byte* canvas, std::size_t canvas_stride) {
  for (std::uint32_t dy = 0; dy < dst.height; ++dy) {
    auto* row = reinterpret_cast<std::uint8_t*>(canvas) +
                static_cast<std::size_t>(dst.y + dy) * canvas_stride +
                static_cast<std::size_t>(dst.x) * 4;
    const Taps& ty = yt[dy];
    for (std::uint32_t dx = 0; dx < dst.width; ++dx) {
      const Taps& tx = xt[dx];
      std::int32_t b = 0, g = 0, r = 0;
      for (int j = 0; j < (ThreeTaps ? 3 : ty.count); ++j) {
        for (int i = 0; i < (ThreeTaps ? 3 : tx.count); ++i) {
          const Rgb p = fetch(tx.index[i], ty.index[j]);
          const std::int32_t w = tx.weight[i] * ty.weight[j];
          b += p.b * w;
          g += p.g * w;
          r += p.r * w;
        }
      }
      row[0] = clamp8((b + 32768) >> 16);
      row[1] = clamp8((g + 32768) >> 16);
      row[2] = clamp8((r + 32768) >> 16);
      row[3] = 255;
      row += 4;
    }
  }
}

template <typename Fetch>
void blit(const Fetch& fetch, Size src, Rect dst, std::byte* canvas, std::size_t canvas_stride) {
  const auto xt = make_taps(src.width, dst.width);
  const auto yt = make_taps(src.height, dst.height);
  // Three taps are used only for downscaling, where the count is constant
  // along each axis. Let the compiler unroll this common 4K-to-720p filter.
  if (xt.front().count == 3 && yt.front().count == 3) {
    blit_taps<true>(fetch, xt, yt, dst, canvas, canvas_stride);
  } else {
    blit_taps<false>(fetch, xt, yt, dst, canvas, canvas_stride);
  }
}

void draw(const VideoFrame& f, Rect dst, std::byte* canvas, std::size_t canvas_stride) {
  const Size src{f.width, f.height};
  const auto p0 = f.plane_bytes(0);
  const auto s0 = f.planes[0].stride;

  switch (f.format) {
    case PixelFormat::Bgra8:
    case PixelFormat::Rgba8: {
      const bool bgra = f.format == PixelFormat::Bgra8;
      if (dst.width == src.width && dst.height == src.height && bgra) {
        // 1:1 copy, forcing opaque alpha.
        for (std::uint32_t y = 0; y < dst.height; ++y) {
          auto* out = canvas + static_cast<std::size_t>(dst.y + y) * canvas_stride + static_cast<std::size_t>(dst.x) * 4;
          std::memcpy(out, p0.data() + static_cast<std::size_t>(y) * s0, std::size_t{dst.width} * 4);
          for (std::uint32_t x = 0; x < dst.width; ++x) out[x * 4 + 3] = std::byte{255};
        }
        return;
      }
      const auto* base = reinterpret_cast<const std::uint8_t*>(p0.data());
      const std::size_t blue = bgra ? 0 : 2;
      const std::size_t red = bgra ? 2 : 0;
      blit([&](std::int32_t x, std::int32_t y) {
             const std::uint8_t* px = base + static_cast<std::size_t>(y) * s0 + static_cast<std::size_t>(x) * 4;
             return Rgb{px[blue], px[1], px[red]};
           }, src, dst, canvas, canvas_stride);
      return;
    }
    case PixelFormat::Nv12: {
      const auto* y0 = reinterpret_cast<const std::uint8_t*>(p0.data());
      const auto* uv = reinterpret_cast<const std::uint8_t*>(f.plane_bytes(1).data());
      const auto s1 = f.planes[1].stride;
      blit([&](std::int32_t x, std::int32_t y) {
             const std::uint8_t* c = uv + static_cast<std::size_t>(y / 2) * s1 + static_cast<std::size_t>(x / 2) * 2;
             return yuv709(y0[static_cast<std::size_t>(y) * s0 + x], c[0], c[1]);
           }, src, dst, canvas, canvas_stride);
      return;
    }
    case PixelFormat::I420: {
      const auto* y0 = reinterpret_cast<const std::uint8_t*>(p0.data());
      const auto* u = reinterpret_cast<const std::uint8_t*>(f.plane_bytes(1).data());
      const auto* v = reinterpret_cast<const std::uint8_t*>(f.plane_bytes(2).data());
      const auto s1 = f.planes[1].stride, s2 = f.planes[2].stride;
      blit([&](std::int32_t x, std::int32_t y) {
             return yuv709(y0[static_cast<std::size_t>(y) * s0 + x],
                           u[static_cast<std::size_t>(y / 2) * s1 + x / 2],
                           v[static_cast<std::size_t>(y / 2) * s2 + x / 2]);
           }, src, dst, canvas, canvas_stride);
      return;
    }
  }
}

}  // namespace

std::vector<Placement> plan_layout(Size canvas, Layout layout,
                                   std::optional<Size> screen,
                                   std::optional<Size> camera) {
  std::vector<Placement> out;
  if (canvas.width == 0 || canvas.height == 0) return out;
  auto usable = [](const std::optional<Size>& s) { return s && s->width > 0 && s->height > 0; };
  const bool has_screen = usable(screen);
  const bool has_camera = usable(camera);

  switch (layout) {
    case Layout::ScreenOnly:
      if (has_screen) out.push_back({SourceSlot::Screen, fit_centered(*screen, canvas)});
      break;
    case Layout::CameraOnly:
      if (has_camera) out.push_back({SourceSlot::Camera, fit_centered(*camera, canvas)});
      break;
    case Layout::ScreenWithCameraOverlay:
      if (has_screen) {
        out.push_back({SourceSlot::Screen, fit_centered(*screen, canvas)});
        if (has_camera) out.push_back({SourceSlot::Camera, overlay_rect(canvas, *camera)});
      } else if (has_camera) {
        out.push_back({SourceSlot::Camera, fit_centered(*camera, canvas)});
      }
      break;
  }
  return out;
}

bool is_valid_frame(const VideoFrame& f) noexcept {
  if (!f.storage || f.width == 0 || f.height == 0 || f.width > kMaxDimension || f.height > kMaxDimension) return false;
  const std::size_t total = f.storage->bytes().size();
  const std::size_t cw = (std::size_t{f.width} + 1) / 2, ch = (std::size_t{f.height} + 1) / 2;
  auto fits = [&](std::size_t plane, std::size_t row_bytes, std::size_t rows) {
    const auto& p = f.planes[plane];
    if (p.stride < row_bytes || rows == 0) return false;
    const std::size_t end = p.offset + (rows - 1) * p.stride + row_bytes;
    return p.offset <= total && end <= total;
  };
  switch (f.format) {
    case PixelFormat::Bgra8:
    case PixelFormat::Rgba8:
      return fits(0, std::size_t{f.width} * 4, f.height);
    case PixelFormat::Nv12:
      return fits(0, f.width, f.height) && fits(1, cw * 2, ch);
    case PixelFormat::I420:
      return fits(0, f.width, f.height) && fits(1, cw, ch) && fits(2, cw, ch);
  }
  return false;
}

Compositor::Compositor(std::uint32_t width, std::uint32_t height)
    : canvas_{width, height} {}

VideoFrame Compositor::compose(Layout layout, const VideoFrame* screen,
                               const VideoFrame* camera, MediaTime pts) const {
  const std::size_t stride = std::size_t{canvas_.width} * 4;
  std::vector<std::byte> bytes(stride * canvas_.height);
  // Opaque black background.
  for (std::size_t i = 3; i < bytes.size(); i += 4) bytes[i] = std::byte{255};

  const VideoFrame* s = screen && is_valid_frame(*screen) ? screen : nullptr;
  const VideoFrame* c = camera && is_valid_frame(*camera) ? camera : nullptr;
  const auto plan = plan_layout(canvas_, layout,
                                s ? std::optional<Size>{Size{s->width, s->height}} : std::nullopt,
                                c ? std::optional<Size>{Size{c->width, c->height}} : std::nullopt);
  for (const Placement& p : plan) {
    draw(p.slot == SourceSlot::Screen ? *s : *c, p.destination, bytes.data(), stride);
  }

  VideoFrame out;
  out.width = canvas_.width;
  out.height = canvas_.height;
  out.format = PixelFormat::Bgra8;
  out.pts = pts;
  out.planes[0] = {0, static_cast<std::uint32_t>(stride)};
  out.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
  return out;
}

}  // namespace obsunix::media
