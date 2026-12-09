#pragma once

// Text measurement and the string handling the frame builder needs. The UTF-8
// helpers keep editing and ellipsizing on code point boundaries.

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace obsunix::ui {

class TextMetrics {
 public:
  virtual ~TextMetrics() = default;
  // Advance width of `utf8` at em size `px` (device pixels).
  virtual float width(std::string_view utf8, float px, bool bold) const = 0;
  virtual float line_height(float px) const { return px * 1.3f; }
};

// Deterministic metrics for tests: every code point is 0.6 em wide.
class FixedMetrics final : public TextMetrics {
 public:
  float width(std::string_view utf8, float px, bool bold) const override;
};

char32_t utf8_decode(std::string_view s, std::size_t& i);  // advances i
void utf8_append(std::string& out, char32_t cp);
std::size_t utf8_prev(std::string_view s, std::size_t i);  // start of the code point before i
std::size_t utf8_next(std::string_view s, std::size_t i);  // start of the code point after i
std::size_t utf8_length(std::string_view s);               // code point count

using WidthFn = std::function<float(std::string_view)>;

// Shortens `s` with a trailing "…" until it fits in `max_width`.
std::string ellipsize(const WidthFn& width, std::string_view s, float max_width);

// Greedy word wrap into at most `max_lines` lines; the last line is ellipsized
// when text remains. Words wider than a line are split.
std::vector<std::string> wrap(const WidthFn& width, std::string_view s, float max_width,
                              std::size_t max_lines);

}  // namespace obsunix::ui
