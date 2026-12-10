#pragma once

// Backend-neutral drawing vocabulary. The studio is described as a DrawList in
// logical pixels; the software rasterizer (tests, screenshots) and the GLES
// renderer (the Wayland window) both consume it. Nothing here knows about
// Wayland, EGL, or the core.

#include <algorithm>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace obsunix::ui {

struct Size {
  float w = 0;
  float h = 0;
  bool operator==(const Size&) const = default;
};

struct Rect {
  float x = 0;
  float y = 0;
  float w = 0;
  float h = 0;

  float right() const { return x + w; }
  float bottom() const { return y + h; }
  bool contains(float px, float py) const {
    return px >= x && px < x + w && py >= y && py < y + h;
  }
  Rect inset(float d) const {
    return {x + d, y + d, std::max(0.0f, w - 2 * d), std::max(0.0f, h - 2 * d)};
  }
  bool intersects(const Rect& o) const {
    return x < o.right() && o.x < right() && y < o.bottom() && o.y < bottom();
  }
  bool within(const Rect& outer, float eps = 0.01f) const {
    return x >= outer.x - eps && y >= outer.y - eps && right() <= outer.right() + eps &&
           bottom() <= outer.bottom() + eps;
  }
  bool operator==(const Rect&) const = default;
};

struct Color {
  std::uint8_t r = 0;
  std::uint8_t g = 0;
  std::uint8_t b = 0;
  std::uint8_t a = 255;
  constexpr Color with_alpha(std::uint8_t alpha) const { return {r, g, b, alpha}; }
  bool operator==(const Color&) const = default;
};

constexpr Color rgb(std::uint32_t hex, std::uint8_t alpha = 255) {
  return {static_cast<std::uint8_t>(hex >> 16), static_cast<std::uint8_t>(hex >> 8),
          static_cast<std::uint8_t>(hex), alpha};
}

enum class TextAlign : std::uint8_t { Left, Center, Right };

struct FillRect {
  Rect rect;
  Color fill;
  float radius = 0;
};

struct StrokeRect {
  Rect rect;
  Color color;
  float width = 1;
  float radius = 0;
};

// One line of text, vertically centered in `box`. `size` is the em size in
// logical pixels. The frame builder has already ellipsized the string to fit.
struct Text {
  std::string text;
  Rect box;
  float size = 14;
  bool bold = false;
  Color color;
  TextAlign align = TextAlign::Left;
};

// Where the newest preview frame is shown (letterboxed inside `box`). `source`
// picks the picture: 0 the horizontal canvas, 1 the vertical one.
struct PreviewSurface {
  Rect box;
  int source = 0;
};

using DrawOp = std::variant<FillRect, StrokeRect, Text, PreviewSurface>;
using DrawList = std::vector<DrawOp>;

}  // namespace obsunix::ui
