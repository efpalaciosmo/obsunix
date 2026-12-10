#pragma once

// CPU renderer for a DrawList. Used by tests and `obsunix-studio-demo --dump`
// to produce pictures of the studio without a compositor or GPU, and as the
// reference for what the GLES renderer should draw.

#include <cstdint>
#include <string>
#include <vector>

#include "draw.hpp"
#include "font.hpp"
#include "obsunix/media.hpp"

namespace obsunix::ui {

struct Image {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba;  // opaque RGBA8

  const std::uint8_t* pixel(int x, int y) const {
    return &rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(x)) * 4];
  }
};

// Renders at `scale` device pixels per logical pixel. `font` may be null, in
// which case text is skipped. `preview` (horizontal canvas) and `vertical` are
// letterboxed into the PreviewSurface boxes that name them; unsupported pixel
// formats draw as flat gray.
Image render(const DrawList& ops, Size logical, float scale, const Font* font,
             const VideoFrame* preview, const VideoFrame* vertical = nullptr);

// Writes an uncompressed PNG. Returns false on I/O failure.
bool write_png(const std::string& path, const Image& image);

// Fits a source of the given size inside `box` preserving aspect ratio.
Rect letterbox(Rect box, float src_w, float src_h);

// Converts any supported frame to tightly packed RGBA8. Returns false for an
// empty or malformed frame (storage too small for its planes).
bool frame_to_rgba(const VideoFrame& frame, std::vector<std::uint8_t>& out);

// Where each glyph of a Text op lands, in device pixels, for a given scale.
// Both renderers use this so they place text identically.
struct PlacedGlyph {
  char32_t codepoint = 0;
  int x = 0;  // left edge of the glyph bitmap
  int y = 0;  // top edge of the glyph bitmap
};
struct PlacedText {
  int px = 0;  // pixel em size
  std::vector<PlacedGlyph> glyphs;
};
PlacedText place_text(const Font& font, const Text& text, float scale);

}  // namespace obsunix::ui
