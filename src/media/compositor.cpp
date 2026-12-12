#include "obsunix/media/compositor.hpp"

#include <pthread.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>

#include "output_pool.hpp"

namespace obsunix::media {

namespace {

constexpr std::uint32_t kMaxDimension = 16384;

// Largest rect with the source's aspect that fits in `box`, centered.
Rect fit_centered(Size src, Rect box) {
  const double sx = static_cast<double>(box.width) / src.width;
  const double sy = static_cast<double>(box.height) / src.height;
  const double s = std::min(sx, sy);
  const auto w = std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::lround(src.width * s)), 1, box.width);
  const auto h = std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::lround(src.height * s)), 1, box.height);
  return {box.x + static_cast<std::int32_t>((box.width - w) / 2),
          box.y + static_cast<std::int32_t>((box.height - h) / 2), w, h};
}

// A layer box in canvas pixels. Both edges are rounded, so boxes that touch in
// fractions touch in pixels.
Rect pixel_box(Size canvas, const LayerRect& r) {
  const auto at = [](float fraction, std::uint32_t size) {
    return static_cast<std::int32_t>(std::lround(static_cast<double>(fraction) * size));
  };
  const std::int32_t left = at(r.x, canvas.width), top = at(r.y, canvas.height);
  const std::int32_t right = at(r.x + r.width, canvas.width), bottom = at(r.y + r.height, canvas.height);
  return {left, top, static_cast<std::uint32_t>(std::max(1, right - left)),
          static_cast<std::uint32_t>(std::max(1, bottom - top))};
}

// The part of `r` inside the canvas; zero size when it misses it.
Rect clip_to(Size canvas, Rect r) {
  const std::int64_t left = std::max<std::int64_t>(r.x, 0);
  const std::int64_t top = std::max<std::int64_t>(r.y, 0);
  const std::int64_t right = std::min<std::int64_t>(std::int64_t{r.x} + r.width, canvas.width);
  const std::int64_t bottom = std::min<std::int64_t>(std::int64_t{r.y} + r.height, canvas.height);
  if (right <= left || bottom <= top) return {};
  return {static_cast<std::int32_t>(left), static_cast<std::int32_t>(top),
          static_cast<std::uint32_t>(right - left), static_cast<std::uint32_t>(bottom - top)};
}

// ------------------------------------------------------------ scaling ----

// Up to three weighted source positions along one axis (weights sum to 256).
struct Taps {
  std::array<std::int32_t, 3> index{};
  std::array<std::int32_t, 3> weight{};
  int count = 0;
};

// Taps for the `count` destination positions starting at `first` of an axis
// scaled from `src` to `dst` samples. Integer arithmetic, so that the GPU
// compositor can pick exactly the same samples.
std::vector<Taps> make_taps(std::uint32_t src, std::uint32_t dst, std::uint32_t first,
                            std::uint32_t count) {
  std::vector<Taps> out(count);
  const auto s = static_cast<std::int64_t>(src), n_dst = static_cast<std::int64_t>(dst);
  const auto clamp_idx = [&](std::int64_t v) {
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(v, 0, s - 1));
  };
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::int64_t d = std::int64_t{first} + i;
    Taps& t = out[i];
    if (src <= dst) {
      // 1:1 or upscale: bilinear between the two samples nearest to
      // (d + 0.5) * src / dst - 0.5.
      const std::int64_t numerator = (2 * d + 1) * s - n_dst, denominator = 2 * n_dst;
      std::int64_t base = numerator / denominator;
      if (base * denominator > numerator) --base;
      const auto frac = static_cast<std::int32_t>(
          ((numerator - base * denominator) * 512 + denominator) / (2 * denominator));
      t.index[0] = clamp_idx(base);
      t.weight[0] = 256 - frac;
      t.index[1] = clamp_idx(base + 1);
      t.weight[1] = frac;
      t.count = frac == 0 ? 1 : 2;
    } else {
      // Downscale: a few evenly spaced samples inside the covered span, at
      // (d + (k + 0.5) / n) * src / dst.
      const int n = static_cast<int>(std::min<std::int64_t>(3, (s + n_dst - 1) / n_dst));
      for (int k = 0; k < n; ++k) {
        t.index[k] = clamp_idx((2 * n * d + 2 * k + 1) * s / (2 * n * n_dst));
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

// A few helpers that share the rows of a large picture: scaling a 4K screen to
// 1080p is more than one core can do 60 times a second.
class BandPool {
 public:
  static BandPool& instance() {
    static BandPool pool(std::clamp(std::thread::hardware_concurrency() / 4, 1u, 3u));
    return pool;
  }

  unsigned bands() const { return static_cast<unsigned>(threads_.size()) + 1; }

  // Calls job(band) for every band, here and on the helpers, and returns when
  // all of them are done.
  void run(const std::function<void(unsigned)>& job) {
    std::lock_guard one_picture(call_mutex_);
    std::unique_lock lock(mutex_);
    job_ = &job;
    next_ = 0;
    count_ = bands();
    wake_.notify_all();
    work(lock);
    done_.wait(lock, [this] { return running_ == 0; });
    count_ = next_ = 0;
  }

 private:
  explicit BandPool(unsigned helpers) {
    for (unsigned i = 0; i < helpers; ++i) {
      threads_.emplace_back([this](std::stop_token stop) {
        pthread_setname_np(pthread_self(), "obsunix-scale");
        std::unique_lock lock(mutex_);
        while (wake_.wait(lock, stop, [this] { return next_ < count_; })) work(lock);
      });
    }
  }

  void work(std::unique_lock<std::mutex>& lock) {
    while (next_ < count_) {
      const unsigned band = next_++;
      ++running_;
      lock.unlock();
      (*job_)(band);
      lock.lock();
      if (--running_ == 0) done_.notify_all();
    }
  }

  std::mutex call_mutex_, mutex_;
  std::condition_variable_any wake_;
  std::condition_variable done_;
  const std::function<void(unsigned)>* job_ = nullptr;
  unsigned next_ = 0, count_ = 0, running_ = 0;
  std::vector<std::jthread> threads_;  // last: stopped and joined first
};

// Pictures smaller than this are not worth waking the helpers for.
constexpr std::uint64_t kBandedPixels = 500'000;

// `Fixed` is the tap count of both axes when it is constant, else 0.
template <int Fixed, typename Fetch>
void blit_taps(const Fetch& fetch, const std::vector<Taps>& xt, const std::vector<Taps>& yt,
               Rect dst, std::byte* canvas, std::size_t canvas_stride, std::uint32_t first,
               std::uint32_t last) {
  for (std::uint32_t dy = first; dy < last; ++dy) {
    auto* row = reinterpret_cast<std::uint8_t*>(canvas) +
                static_cast<std::size_t>(dst.y + dy) * canvas_stride +
                static_cast<std::size_t>(dst.x) * 4;
    const Taps& ty = yt[dy];
    for (std::uint32_t dx = 0; dx < dst.width; ++dx) {
      const Taps& tx = xt[dx];
      std::int32_t b = 0, g = 0, r = 0;
      for (int j = 0; j < (Fixed ? Fixed : ty.count); ++j) {
        for (int i = 0; i < (Fixed ? Fixed : tx.count); ++i) {
          const Rgb p = fetch(tx.index[i], ty.index[j]);
          // Two-tap downscaling always assigns equal weights on both axes.
          const std::int32_t w = Fixed == 2 ? 128 * 128 : tx.weight[i] * ty.weight[j];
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

// Scales `src` to `dst` and writes the part of it inside `clip` (canvas pixels,
// within `dst`).
template <typename Fetch>
void blit(const Fetch& fetch, Size src, Rect dst, Rect clip, std::byte* canvas,
          std::size_t canvas_stride) {
  const auto xt = make_taps(src.width, dst.width, static_cast<std::uint32_t>(clip.x - dst.x), clip.width);
  const auto yt = make_taps(src.height, dst.height, static_cast<std::uint32_t>(clip.y - dst.y), clip.height);
  // Downscaling uses the same tap count all along each axis. Let the compiler
  // unroll the two common filters, 4K to 720p (3x) and 4K to 1080p (2x).
  const bool shrinks = dst.width < src.width && dst.height < src.height;
  const int tx = xt.front().count, ty = yt.front().count;
  const auto rows = [&](std::uint32_t first, std::uint32_t last) {
    if (shrinks && tx == 3 && ty == 3) {
      blit_taps<3>(fetch, xt, yt, clip, canvas, canvas_stride, first, last);
    } else if (shrinks && tx == 2 && ty == 2) {
      blit_taps<2>(fetch, xt, yt, clip, canvas, canvas_stride, first, last);
    } else {
      blit_taps<0>(fetch, xt, yt, clip, canvas, canvas_stride, first, last);
    }
  };
  if (std::uint64_t{clip.width} * clip.height < kBandedPixels) return rows(0, clip.height);
  BandPool& pool = BandPool::instance();
  const std::uint32_t bands = pool.bands();
  pool.run([&](unsigned band) {
    rows(clip.height * band / bands, clip.height * (band + 1) / bands);
  });
}

void draw(const VideoFrame& f, Rect dst, Rect clip, std::byte* canvas, std::size_t canvas_stride) {
  const Size src{f.width, f.height};
  const auto p0 = f.plane_bytes(0);
  const auto s0 = f.planes[0].stride;

  switch (f.format) {
    case PixelFormat::Bgra8:
    case PixelFormat::Rgba8: {
      const bool bgra = f.format == PixelFormat::Bgra8;
      if (dst.width == src.width && dst.height == src.height && bgra) {
        // 1:1 copy, forcing opaque alpha.
        const auto skip_x = static_cast<std::size_t>(clip.x - dst.x) * 4;
        const auto skip_y = static_cast<std::size_t>(clip.y - dst.y);
        for (std::uint32_t y = 0; y < clip.height; ++y) {
          auto* out = canvas + static_cast<std::size_t>(clip.y + y) * canvas_stride + static_cast<std::size_t>(clip.x) * 4;
          const auto* in = p0.data() + (skip_y + y) * s0 + skip_x;
          for (std::uint32_t x = 0; x < clip.width; ++x) {
            std::memcpy(out + x * 4, in + x * 4, 4);
            out[x * 4 + 3] = std::byte{255};
          }
        }
        return;
      }
      const auto* base = reinterpret_cast<const std::uint8_t*>(p0.data());
      const std::size_t blue = bgra ? 0 : 2;
      const std::size_t red = bgra ? 2 : 0;
      blit([&](std::int32_t x, std::int32_t y) {
             const std::uint8_t* px = base + static_cast<std::size_t>(y) * s0 + static_cast<std::size_t>(x) * 4;
             return Rgb{px[blue], px[1], px[red]};
           }, src, dst, clip, canvas, canvas_stride);
      return;
    }
    case PixelFormat::Nv12: {
      const auto* y0 = reinterpret_cast<const std::uint8_t*>(p0.data());
      const auto* uv = reinterpret_cast<const std::uint8_t*>(f.plane_bytes(1).data());
      const auto s1 = f.planes[1].stride;
      blit([&](std::int32_t x, std::int32_t y) {
             const std::uint8_t* c = uv + static_cast<std::size_t>(y / 2) * s1 + static_cast<std::size_t>(x / 2) * 2;
             return yuv709(y0[static_cast<std::size_t>(y) * s0 + x], c[0], c[1]);
           }, src, dst, clip, canvas, canvas_stride);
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
           }, src, dst, clip, canvas, canvas_stride);
      return;
    }
  }
}

// Premultiplied source over an opaque canvas.
void blend(const Placement& p, Rect clip, std::byte* canvas, std::size_t canvas_stride) {
  const std::size_t stride = std::size_t{p.destination.width} * 4;
  const auto pixels = p.overlay->bytes();
  if (clip.width == 0 || pixels.size() < stride * p.destination.height) return;
  for (std::uint32_t y = 0; y < clip.height; ++y) {
    const auto row = static_cast<std::size_t>(clip.y - p.destination.y) + y;
    const auto* in = reinterpret_cast<const std::uint8_t*>(pixels.data()) + row * stride +
                     static_cast<std::size_t>(clip.x - p.destination.x) * 4;
    auto* out = reinterpret_cast<std::uint8_t*>(canvas) +
                static_cast<std::size_t>(clip.y + static_cast<std::int32_t>(y)) * canvas_stride +
                static_cast<std::size_t>(clip.x) * 4;
    for (std::uint32_t x = 0; x < clip.width; ++x, in += 4, out += 4) {
      const unsigned keep = 255u - in[3];
      for (int c = 0; c < 3; ++c) {
        out[c] = static_cast<std::uint8_t>(std::min(255u, in[c] + (out[c] * keep + 127u) / 255u));
      }
    }
  }
}

}  // namespace

std::vector<Placement> plan_canvas(Size canvas, const CanvasScene& scene,
                                   std::optional<Size> screen,
                                   std::optional<Size> camera) {
  std::vector<Placement> out;
  if (canvas.width == 0 || canvas.height == 0) return out;
  for (const Layer& layer : scene.layers) {
    const auto& source = layer.slot == SourceSlot::Screen ? screen : camera;
    if (!layer.visible || !source || source->width == 0 || source->height == 0 || !is_valid(layer.rect)) {
      continue;
    }
    const Rect destination = fit_centered(*source, pixel_box(canvas, layer.rect));
    if (clip_to(canvas, destination).width == 0) continue;
    out.push_back({layer.slot, destination, nullptr});
  }
  return out;
}

Size box_size(Size canvas, const LayerRect& rect) {
  const Rect box = pixel_box(canvas, rect);
  return {box.width, box.height};
}

void place_overlay(std::vector<Placement>& plan, Size canvas, const LayerRect& rect,
                   const VideoFrame& picture) {
  if (!is_valid(rect) || !is_valid_frame(picture) || picture.format != PixelFormat::Bgra8 ||
      picture.planes[0].offset != 0 || picture.planes[0].stride != picture.width * 4) {
    return;
  }
  const Rect box = pixel_box(canvas, rect);
  const Rect destination{
      box.x + (static_cast<std::int32_t>(box.width) - static_cast<std::int32_t>(picture.width)) / 2,
      box.y + (static_cast<std::int32_t>(box.height) - static_cast<std::int32_t>(picture.height)) / 2,
      picture.width, picture.height};
  if (clip_to(canvas, destination).width == 0) return;
  plan.push_back({SourceSlot::Screen, destination, picture.storage});
}

bool is_valid_frame(const VideoFrame& f) noexcept {
  if (!f.storage || f.width == 0 || f.height == 0 || f.width > kMaxDimension || f.height > kMaxDimension) return false;
  const std::size_t total = f.storage->size();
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
    : canvas_{width, height}, pool_(std::make_shared<OutputPool>()) {}

VideoFrame Compositor::compose(const CanvasScene& scene, const VideoFrame* screen,
                               const VideoFrame* camera, MediaTime pts) const {
  auto size = [](const VideoFrame* f) {
    return f && is_valid_frame(*f) ? std::optional<Size>{Size{f->width, f->height}} : std::nullopt;
  };
  return compose(plan_canvas(canvas_, scene, size(screen), size(camera)), screen, camera, pts);
}

VideoFrame Compositor::compose(const std::vector<Placement>& plan, const VideoFrame* screen,
                               const VideoFrame* camera, MediaTime pts) const {
  const std::size_t stride = std::size_t{canvas_.width} * 4;
  auto storage = pool_->take(stride * canvas_.height);
  auto* bytes = storage->writable();
  // A full-canvas video layer writes every channel, including alpha. Only
  // clear if the first drawable layer needs a background, or none draws.
  bool initialized = false;
  const auto clear = [&] {
    constexpr std::byte black[] = {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255}};
    for (std::size_t i = 0; i < stride * canvas_.height; i += 4) {
      std::memcpy(bytes + i, black, 4);
    }
    initialized = true;
  };

  for (const Placement& p : plan) {
    if (p.overlay) {
      if (!initialized) clear();
      blend(p, clip_to(canvas_, p.destination), bytes, stride);
      continue;
    }
    const VideoFrame* source = p.slot == SourceSlot::Screen ? screen : camera;
    const Rect clip = clip_to(canvas_, p.destination);
    // Storage whose memory cannot be mapped has a size but no bytes.
    if (!source || !is_valid_frame(*source) || clip.width == 0 || source->storage->bytes().empty()) {
      continue;
    }
    if (!initialized && (clip.width != canvas_.width || clip.height != canvas_.height)) clear();
    draw(*source, p.destination, clip, bytes, stride);
    initialized = true;
  }
  if (!initialized) clear();

  VideoFrame out;
  out.width = canvas_.width;
  out.height = canvas_.height;
  out.format = PixelFormat::Bgra8;
  out.pts = pts;
  out.planes[0] = {0, static_cast<std::uint32_t>(stride)};
  out.storage = std::move(storage);
  return out;
}

}  // namespace obsunix::media
