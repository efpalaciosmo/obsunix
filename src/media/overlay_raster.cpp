#include "obsunix/media/overlay_raster.hpp"

#include <pango/pangocairo.h>
#ifdef OBSUNIX_OVERLAYS_HAVE_JPEG
#include <turbojpeg.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <numbers>
#include <utility>
#include <vector>

namespace obsunix::media {
namespace {

// No overlay picture is drawn larger than this on a side.
constexpr std::uint32_t kLargestSide = 4096;
// Images beyond these are refused before they are decoded.
constexpr std::uint64_t kLargestImageSide = 16384;
constexpr std::uint64_t kLargestImagePixels = 40'000'000;
constexpr std::uintmax_t kLargestImageFile = 64u * 1024 * 1024;

VideoFrame packed_frame(std::uint32_t width, std::uint32_t height, std::vector<std::byte> bytes) {
  VideoFrame out;
  out.width = width;
  out.height = height;
  out.format = PixelFormat::Bgra8;
  out.planes[0] = {0, width * 4};
  out.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
  return out;
}

void rounded_rectangle(cairo_t* cr, double w, double h, double radius) {
  constexpr double quarter = std::numbers::pi / 2;
  cairo_new_sub_path(cr);
  cairo_arc(cr, w - radius, radius, radius, -quarter, 0);
  cairo_arc(cr, w - radius, h - radius, radius, 0, quarter);
  cairo_arc(cr, radius, h - radius, radius, quarter, 2 * quarter);
  cairo_arc(cr, radius, radius, radius, 2 * quarter, 3 * quarter);
  cairo_close_path(cr);
}

class Rasterizer final : public OverlayRasterizer {
 public:
  explicit Rasterizer(std::string font_family) : family_(std::move(font_family)) {}
  ~Rasterizer() override {
    for (const auto& entry : decoded_) cairo_surface_destroy(entry.surface);
  }

  std::optional<VideoFrame> render(const Overlay& overlay, Size box) override {
    box.width = std::min(box.width, kLargestSide);
    box.height = std::min(box.height, kLargestSide);
    if (box.width == 0 || box.height == 0 || overlay.content.empty()) return std::nullopt;
    return overlay.kind == OverlayKind::Text ? text(overlay, box) : image(overlay.content, box);
  }

 private:
  // One line of text sized to fill the box's height, smaller if that is what it
  // takes to fit its width.
  std::optional<VideoFrame> text(const Overlay& o, Size box) const {
    if (!g_utf8_validate(o.content.data(), static_cast<gssize>(o.content.size()), nullptr)) {
      return std::nullopt;
    }
    PangoFontMap* fonts = pango_cairo_font_map_get_default();
    PangoContext* context = pango_font_map_create_context(fonts);
    PangoLayout* layout = pango_layout_new(context);
    PangoFontDescription* font = pango_font_description_new();
    pango_font_description_set_family(font, family_.c_str());
    pango_font_description_set_weight(font, PANGO_WEIGHT_BOLD);
    pango_layout_set_text(layout, o.content.data(), static_cast<int>(o.content.size()));

    double size = std::max(1.0, box.height * 0.6);
    int width = 0, height = 0;
    double pad_x = 0, pad_y = 0;
    const auto measure = [&] {
      pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
      pango_layout_set_font_description(layout, font);
      pango_layout_get_pixel_size(layout, &width, &height);
      pad_x = o.backdrop ? size * 0.5 : size * 0.1;
      pad_y = o.backdrop ? size * 0.18 : 0;
    };
    for (int attempt = 0; attempt < 4; ++attempt) {
      measure();
      const double fit = std::min(box.width / (width + 2 * pad_x),
                                  box.height / (height + 2 * pad_y));
      if (fit >= 1.0 || size <= 1.0) break;
      size = std::max(1.0, size * fit * 0.99);
    }
    measure();

    const auto w = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::ceil(width + 2 * pad_x)), 1, box.width);
    const auto h = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::ceil(height + 2 * pad_y)), 1, box.height);
    // Cairo's ARGB32 is premultiplied BGRA in memory on little-endian hosts.
    std::vector<std::byte> bytes(std::size_t{w} * h * 4);
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        reinterpret_cast<unsigned char*>(bytes.data()), CAIRO_FORMAT_ARGB32, static_cast<int>(w),
        static_cast<int>(h), static_cast<int>(w * 4));
    cairo_t* cr = cairo_create(surface);
    if (o.backdrop) {
      // Dark behind light text, light behind black.
      if (o.color == TextColor::Black) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
      } else {
        cairo_set_source_rgba(cr, 0x1d / 255.0, 0x1d / 255.0, 0x20 / 255.0, 0.80);
      }
      rounded_rectangle(cr, w, h, std::min(size * 0.25, std::min(w, h) / 2.0));
      cairo_fill(cr);
    }
    switch (o.color) {
      case TextColor::White: cairo_set_source_rgb(cr, 1, 1, 1); break;
      case TextColor::Orange: cairo_set_source_rgb(cr, 1.0, 0x78 / 255.0, 0); break;
      case TextColor::Black: cairo_set_source_rgb(cr, 0, 0, 0); break;
    }
    cairo_move_to(cr, (w - width) / 2.0, (h - height) / 2.0);
    pango_cairo_update_layout(cr, layout);
    pango_cairo_show_layout(cr, layout);
    const bool ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    cairo_surface_destroy(surface);
    pango_font_description_free(font);
    g_object_unref(layout);
    g_object_unref(context);
    if (!ok) return std::nullopt;
    return packed_frame(w, h, std::move(bytes));
  }

  // The image fitted into the box, its aspect kept. PNG and JPEG, told apart by
  // their first bytes and decoded here.
  std::optional<VideoFrame> image(const std::string& path, Size box) {
    const std::lock_guard lock(mutex_);
    cairo_surface_t* source = decoded(path);
    if (!source) return std::nullopt;
    const int natural_w = cairo_image_surface_get_width(source);
    const int natural_h = cairo_image_surface_get_height(source);
    const double scale = std::min(static_cast<double>(box.width) / natural_w,
                                  static_cast<double>(box.height) / natural_h);
    const auto w = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::lround(natural_w * scale)), 1, box.width);
    const auto h = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::lround(natural_h * scale)), 1, box.height);
    std::vector<std::byte> bytes(std::size_t{w} * h * 4);
    cairo_surface_t* target = cairo_image_surface_create_for_data(
        reinterpret_cast<unsigned char*>(bytes.data()), CAIRO_FORMAT_ARGB32, static_cast<int>(w),
        static_cast<int>(h), static_cast<int>(w * 4));
    cairo_t* cr = cairo_create(target);
    cairo_scale(cr, static_cast<double>(w) / natural_w, static_cast<double>(h) / natural_h);
    cairo_set_source_surface(cr, source, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_paint(cr);
    const bool ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    cairo_surface_flush(target);
    cairo_surface_destroy(target);
    if (!ok) return std::nullopt;
    return packed_frame(w, h, std::move(bytes));
  }

  // The decoded picture, owned by the cache. Dragging a corner draws the same
  // file many times over, and decoding it each time would stall the studio.
  cairo_surface_t* decoded(const std::string& path) {
    std::error_code error;
    const auto written = std::filesystem::last_write_time(path, error);
    if (error) return nullptr;
    for (auto it = decoded_.begin(); it != decoded_.end(); ++it) {
      if (it->path != path) continue;
      if (it->written == written) return it->surface;
      cairo_surface_destroy(it->surface);
      decoded_.erase(it);
      break;
    }
    cairo_surface_t* surface = decode(path);
    if (!surface) return nullptr;
    decoded_.push_back({path, written, surface});
    const auto pixels = [](const Decoded& d) {
      return static_cast<std::uint64_t>(cairo_image_surface_get_width(d.surface)) *
             static_cast<std::uint64_t>(cairo_image_surface_get_height(d.surface));
    };
    std::uint64_t total = 0;
    for (const auto& entry : decoded_) total += pixels(entry);
    while (decoded_.size() > 1 && (decoded_.size() > 16 || total > kLargestImagePixels)) {
      total -= pixels(decoded_.front());
      cairo_surface_destroy(decoded_.front().surface);
      decoded_.erase(decoded_.begin());
    }
    return surface;
  }

  static bool usable_size(std::uint64_t w, std::uint64_t h) {
    return w > 0 && h > 0 && w <= kLargestImageSide && h <= kLargestImageSide &&
           w * h <= kLargestImagePixels;
  }

  // A cairo surface the caller destroys, or null.
  static cairo_surface_t* decode(const std::string& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size < 24 || size > kLargestImageFile ||
        !std::filesystem::is_regular_file(path, error)) {
      return nullptr;
    }
    std::vector<unsigned char> file(static_cast<std::size_t>(size));
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(size))) {
      return nullptr;
    }
    constexpr unsigned char kPng[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (std::memcmp(file.data(), kPng, sizeof kPng) == 0) {
      const auto number = [&](std::size_t at) {
        return std::uint32_t{file[at]} << 24 | std::uint32_t{file[at + 1]} << 16 |
               std::uint32_t{file[at + 2]} << 8 | std::uint32_t{file[at + 3]};
      };
      // The header chunk comes first: refuse a huge picture before decoding it.
      if (!usable_size(number(16), number(20))) return nullptr;
      cairo_surface_t* surface = cairo_image_surface_create_from_png(path.c_str());
      if (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS) return surface;
      cairo_surface_destroy(surface);
      return nullptr;
    }
#ifdef OBSUNIX_OVERLAYS_HAVE_JPEG
    if (file[0] == 0xff && file[1] == 0xd8) return decode_jpeg(file);
#endif
    return nullptr;
  }

#ifdef OBSUNIX_OVERLAYS_HAVE_JPEG
  static cairo_surface_t* decode_jpeg(const std::vector<unsigned char>& file) {
    const std::unique_ptr<void, int (*)(void*)> jpeg(tjInitDecompress(), tjDestroy);
    int w = 0, h = 0, subsampling = 0, colorspace = 0;
    if (!jpeg || tjDecompressHeader3(jpeg.get(), file.data(), file.size(), &w, &h, &subsampling,
                                     &colorspace) != 0 ||
        !usable_size(static_cast<std::uint64_t>(w), static_cast<std::uint64_t>(h))) {
      return nullptr;
    }
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS ||
        tjDecompress2(jpeg.get(), file.data(), file.size(), cairo_image_surface_get_data(surface),
                      w, cairo_image_surface_get_stride(surface), h, TJPF_BGRA,
                      TJFLAG_ACCURATEDCT) != 0) {
      cairo_surface_destroy(surface);
      return nullptr;
    }
    cairo_surface_mark_dirty(surface);
    return surface;
  }
#endif

  struct Decoded {
    std::string path;
    std::filesystem::file_time_type written;
    cairo_surface_t* surface;
  };
  std::mutex mutex_;
  std::vector<Decoded> decoded_;  // oldest first
  const std::string family_;
};

}  // namespace

std::shared_ptr<OverlayRasterizer> make_overlay_rasterizer(std::string font_family) {
  return std::make_shared<Rasterizer>(std::move(font_family));
}

}  // namespace obsunix::media
