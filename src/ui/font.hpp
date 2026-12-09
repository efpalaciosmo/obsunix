#pragma once

// FreeType glyph source shared by every renderer, found through fontconfig so
// the desktop's configured font (JetBrainsMono Nerd Font on this system) is
// used and a Flatpak runtime falls back to whatever it ships.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "text.hpp"

namespace obsunix::ui {

struct Glyph {
  int width = 0;   // bitmap size in device pixels
  int height = 0;
  int left = 0;    // pen to bitmap left edge
  int top = 0;     // baseline to bitmap top edge (positive up)
  float advance = 0;
  std::vector<std::uint8_t> alpha;  // width*height coverage
};

class Font final : public TextMetrics {
 public:
  // Resolves `family` (plus a bold face) through fontconfig. Null if no usable
  // font file exists.
  static std::unique_ptr<Font> open(const std::string& family);
  ~Font() override;
  Font(const Font&) = delete;
  Font& operator=(const Font&) = delete;

  float width(std::string_view utf8, float px, bool bold) const override;
  float line_height(float px) const override;

  // Cached glyph at an integer pixel size. A code point the font lacks yields
  // an empty glyph with the width of a space.
  const Glyph& glyph(char32_t codepoint, int px, bool bold) const;
  float ascent(int px) const;
  float descent(int px) const;  // positive
  const std::string& description() const;

  static int pixel_size(float px);

 private:
  Font();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::ui
