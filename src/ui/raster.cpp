#include "raster.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>

namespace obsunix::ui {
namespace {

struct Canvas {
  Image& img;

  void blend(int x, int y, Color c, float coverage) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
    const float a = coverage * (static_cast<float>(c.a) / 255.0f);
    if (a <= 0.0f) return;
    auto* p = &img.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(img.width) +
                         static_cast<std::size_t>(x)) * 4];
    p[0] = static_cast<std::uint8_t>(static_cast<float>(p[0]) * (1 - a) + static_cast<float>(c.r) * a + 0.5f);
    p[1] = static_cast<std::uint8_t>(static_cast<float>(p[1]) * (1 - a) + static_cast<float>(c.g) * a + 0.5f);
    p[2] = static_cast<std::uint8_t>(static_cast<float>(p[2]) * (1 - a) + static_cast<float>(c.b) * a + 0.5f);
    p[3] = 255;
  }
};

// Coverage of the pixel centered at (px, py) by a rounded rectangle.
float rrect_coverage(float px, float py, const Rect& r, float radius) {
  const float hx = r.w / 2, hy = r.h / 2;
  const float cx = r.x + hx, cy = r.y + hy;
  const float rad = std::min({radius, hx, hy});
  const float qx = std::fabs(px - cx) - (hx - rad);
  const float qy = std::fabs(py - cy) - (hy - rad);
  const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
  const float d = outside + std::min(std::max(qx, qy), 0.0f) - rad;
  return std::clamp(0.5f - d, 0.0f, 1.0f);
}

Rect scaled(Rect r, float s) { return {r.x * s, r.y * s, r.w * s, r.h * s}; }

void fill_rrect(Canvas& cv, Rect r, Color c, float radius) {
  const int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
  const int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
  const int x1 = std::min(cv.img.width, static_cast<int>(std::ceil(r.right())));
  const int y1 = std::min(cv.img.height, static_cast<int>(std::ceil(r.bottom())));
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      cv.blend(x, y, c, rrect_coverage(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, r, radius));
    }
  }
}

void stroke_rrect(Canvas& cv, Rect r, Color c, float w, float radius) {
  const Rect inner = r.inset(w);
  const float inner_radius = std::max(0.0f, radius - w);
  const int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
  const int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
  const int x1 = std::min(cv.img.width, static_cast<int>(std::ceil(r.right())));
  const int y1 = std::min(cv.img.height, static_cast<int>(std::ceil(r.bottom())));
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
      const float cov = rrect_coverage(px, py, r, radius) * (1.0f - rrect_coverage(px, py, inner, inner_radius));
      cv.blend(x, y, c, cov);
    }
  }
}

void draw_text(Canvas& cv, const Font& font, const Text& t, float scale) {
  const auto placed = place_text(font, t, scale);
  for (const auto& pg : placed.glyphs) {
    const auto& g = font.glyph(pg.codepoint, placed.px, t.bold);
    for (int y = 0; y < g.height; ++y) {
      for (int x = 0; x < g.width; ++x) {
        const auto a = g.alpha[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.width) +
                               static_cast<std::size_t>(x)];
        if (a) cv.blend(pg.x + x, pg.y + y, t.color, static_cast<float>(a) / 255.0f);
      }
    }
  }
}

void draw_preview(Canvas& cv, Rect box, const VideoFrame* frame) {
  if (!frame || frame->width == 0 || frame->height == 0) return;
  std::vector<std::uint8_t> rgba;
  const bool have = frame_to_rgba(*frame, rgba);
  const Rect dst = letterbox(box, static_cast<float>(frame->width), static_cast<float>(frame->height));
  const int x0 = std::max(0, static_cast<int>(std::floor(dst.x)));
  const int y0 = std::max(0, static_cast<int>(std::floor(dst.y)));
  const int x1 = std::min(cv.img.width, static_cast<int>(std::ceil(dst.right())));
  const int y1 = std::min(cv.img.height, static_cast<int>(std::ceil(dst.bottom())));
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      Color c{96, 96, 96, 255};
      if (have) {
        const auto sx = std::min<std::size_t>(frame->width - 1, static_cast<std::size_t>(
            std::max(0.0f, (static_cast<float>(x) + 0.5f - dst.x) / dst.w * static_cast<float>(frame->width))));
        const auto sy = std::min<std::size_t>(frame->height - 1, static_cast<std::size_t>(
            std::max(0.0f, (static_cast<float>(y) + 0.5f - dst.y) / dst.h * static_cast<float>(frame->height))));
        const auto* p = &rgba[(sy * frame->width + sx) * 4];
        c = {p[0], p[1], p[2], 255};
      }
      cv.blend(x, y, c, 1.0f);
    }
  }
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t n, std::uint32_t crc = 0) {
  static const auto table = [] {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (std::size_t i = 0; i < n; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

void put32(std::vector<std::uint8_t>& v, std::uint32_t x) {
  v.push_back(static_cast<std::uint8_t>(x >> 24));
  v.push_back(static_cast<std::uint8_t>(x >> 16));
  v.push_back(static_cast<std::uint8_t>(x >> 8));
  v.push_back(static_cast<std::uint8_t>(x));
}

void chunk(std::vector<std::uint8_t>& out, const char type[4], const std::vector<std::uint8_t>& data) {
  put32(out, static_cast<std::uint32_t>(data.size()));
  std::vector<std::uint8_t> body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  out.insert(out.end(), body.begin(), body.end());
  put32(out, crc32(body.data(), body.size()));
}

}  // namespace

PlacedText place_text(const Font& font, const Text& t, float scale) {
  PlacedText out;
  out.px = Font::pixel_size(t.size * scale);
  const Rect box = scaled(t.box, scale);
  const float width = font.width(t.text, static_cast<float>(out.px), t.bold);
  float pen = box.x;
  if (t.align == TextAlign::Center) pen = box.x + (box.w - width) / 2;
  if (t.align == TextAlign::Right) pen = box.right() - width;
  const float ascent = font.ascent(out.px), descent = font.descent(out.px);
  const float baseline = std::round(box.y + (box.h - (ascent + descent)) / 2 + ascent);
  for (std::size_t i = 0; i < t.text.size();) {
    const char32_t cp = utf8_decode(t.text, i);
    const auto& g = font.glyph(cp, out.px, t.bold);
    out.glyphs.push_back({cp, static_cast<int>(std::lround(pen)) + g.left,
                          static_cast<int>(baseline) - g.top});
    pen += g.advance;
  }
  return out;
}

bool frame_to_rgba(const VideoFrame& f, std::vector<std::uint8_t>& out) {
  if (f.width == 0 || f.height == 0 || !f.storage) return false;
  const std::size_t w = f.width, h = f.height;
  out.assign(w * h * 4, 255);
  const auto clamp8 = [](float v) {
    return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f);
  };
  const auto yuv = [&](float y, float u, float v, std::uint8_t* px) {
    // BT.709, limited range.
    const float yy = 1.164f * (y - 16.0f), uu = u - 128.0f, vv = v - 128.0f;
    px[0] = clamp8(yy + 1.793f * vv);
    px[1] = clamp8(yy - 0.213f * uu - 0.533f * vv);
    px[2] = clamp8(yy + 2.112f * uu);
  };
  const auto byte_at = [](std::span<const std::byte> s, std::size_t i) {
    return static_cast<std::uint8_t>(s[i]);
  };
  switch (f.format) {
    case PixelFormat::Bgra8:
    case PixelFormat::Rgba8: {
      const auto src = f.plane_bytes(0);
      const std::size_t stride = f.planes[0].stride;
      if (stride < w * 4 || src.size() < stride * (h - 1) + w * 4) return false;
      const bool bgr = f.format == PixelFormat::Bgra8;
      for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
          const auto o = y * stride + x * 4;
          auto* d = &out[(y * w + x) * 4];
          d[0] = byte_at(src, o + (bgr ? 2 : 0));
          d[1] = byte_at(src, o + 1);
          d[2] = byte_at(src, o + (bgr ? 0 : 2));
          d[3] = 255;
        }
      }
      return true;
    }
    case PixelFormat::Nv12: {
      const auto luma = f.plane_bytes(0);
      const auto chroma = f.plane_bytes(1);
      const std::size_t ys = f.planes[0].stride, cs = f.planes[1].stride;
      if (ys < w || cs < (w & ~std::size_t{1}) || luma.size() < ys * (h - 1) + w ||
          chroma.size() < cs * ((h - 1) / 2) + ((w - 1) / 2) * 2 + 2) {
        return false;
      }
      for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
          const auto c = (y / 2) * cs + (x / 2) * 2;
          yuv(byte_at(luma, y * ys + x), byte_at(chroma, c), byte_at(chroma, c + 1), &out[(y * w + x) * 4]);
        }
      }
      return true;
    }
    case PixelFormat::I420: {
      const auto luma = f.plane_bytes(0);
      const auto u = f.plane_bytes(1);
      const auto v = f.plane_bytes(2);
      const std::size_t ys = f.planes[0].stride, us = f.planes[1].stride, vs = f.planes[2].stride;
      if (ys < w || luma.size() < ys * (h - 1) + w || u.size() < us * ((h - 1) / 2) + (w - 1) / 2 + 1 ||
          v.size() < vs * ((h - 1) / 2) + (w - 1) / 2 + 1) {
        return false;
      }
      for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
          yuv(byte_at(luma, y * ys + x), byte_at(u, (y / 2) * us + x / 2), byte_at(v, (y / 2) * vs + x / 2),
              &out[(y * w + x) * 4]);
        }
      }
      return true;
    }
  }
  return false;
}

Rect letterbox(Rect box, float src_w, float src_h) {
  if (src_w <= 0 || src_h <= 0 || box.w <= 0 || box.h <= 0) return {box.x, box.y, 0, 0};
  const float scale = std::min(box.w / src_w, box.h / src_h);
  const float w = src_w * scale, h = src_h * scale;
  return {box.x + (box.w - w) / 2, box.y + (box.h - h) / 2, w, h};
}

Image render(const DrawList& ops, Size logical, float scale, const Font* font,
             const VideoFrame* preview, const VideoFrame* vertical) {
  Image img;
  img.width = std::max(1, static_cast<int>(std::lround(logical.w * scale)));
  img.height = std::max(1, static_cast<int>(std::lround(logical.h * scale)));
  img.rgba.assign(static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height) * 4, 0);
  for (std::size_t i = 3; i < img.rgba.size(); i += 4) img.rgba[i] = 255;
  Canvas cv{img};
  for (const auto& op : ops) {
    if (const auto* f = std::get_if<FillRect>(&op)) {
      fill_rrect(cv, scaled(f->rect, scale), f->fill, f->radius * scale);
    } else if (const auto* s = std::get_if<StrokeRect>(&op)) {
      stroke_rrect(cv, scaled(s->rect, scale), s->color, s->width * scale, s->radius * scale);
    } else if (const auto* t = std::get_if<Text>(&op)) {
      if (font) draw_text(cv, *font, *t, scale);
    } else if (const auto* p = std::get_if<PreviewSurface>(&op)) {
      draw_preview(cv, scaled(p->box, scale), p->source == 0 ? preview : vertical);
    }
  }
  return img;
}

bool write_png(const std::string& path, const Image& image) {
  std::vector<std::uint8_t> raw;
  const auto stride = static_cast<std::size_t>(image.width) * 4;
  raw.reserve((stride + 1) * static_cast<std::size_t>(image.height));
  for (int y = 0; y < image.height; ++y) {
    raw.push_back(0);  // filter: none
    const auto* row = &image.rgba[static_cast<std::size_t>(y) * stride];
    raw.insert(raw.end(), row, row + stride);
  }
  // zlib stream of stored blocks.
  std::vector<std::uint8_t> z{0x78, 0x01};
  for (std::size_t pos = 0; pos < raw.size() || pos == 0;) {
    const std::size_t n = std::min<std::size_t>(65535, raw.size() - pos);
    const bool last = pos + n >= raw.size();
    z.push_back(last ? 1 : 0);
    z.push_back(static_cast<std::uint8_t>(n & 0xFF));
    z.push_back(static_cast<std::uint8_t>(n >> 8));
    z.push_back(static_cast<std::uint8_t>(~n & 0xFF));
    z.push_back(static_cast<std::uint8_t>((~n >> 8) & 0xFF));
    z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
             raw.begin() + static_cast<std::ptrdiff_t>(pos + n));
    pos += n;
    if (last) break;
  }
  std::uint32_t a = 1, b = 0;
  for (auto byte : raw) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  put32(z, (b << 16) | a);

  std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::uint8_t> ihdr;
  put32(ihdr, static_cast<std::uint32_t>(image.width));
  put32(ihdr, static_cast<std::uint32_t>(image.height));
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA
  chunk(png, "IHDR", ihdr);
  chunk(png, "IDAT", z);
  chunk(png, "IEND", {});

  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
  return std::fclose(f) == 0 && ok;
}

}  // namespace obsunix::ui
