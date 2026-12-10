#pragma once

// Draws a DrawList with OpenGL ES 2.0. Needs a current context and a loader
// for GL entry points (eglGetProcAddress), so the studio window does not link
// libGLESv2 and runs wherever EGL does. Output matches the software renderer:
// the same signed-distance rounded rectangles and the same glyph placement.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "draw.hpp"
#include "font.hpp"
#include "raster.hpp"
#include "obsunix/media.hpp"

namespace obsunix::ui {

using GlLoader = void* (*)(const char* name);

class GlRenderer {
 public:
  // Returns null if a required entry point or a shader is missing. The GL
  // context must be current.
  static std::unique_ptr<GlRenderer> create(const Font& font, GlLoader loader, std::string* error);
  ~GlRenderer();

  // `buffer_w/h` is the size of the framebuffer in device pixels; coordinates
  // in `ops` are logical and multiplied by `scale`. `preview` (horizontal) and
  // `vertical` are uploaded when their `new_` flag is set and reused
  // otherwise; uploading null clears that picture.
  void render(const DrawList& ops, int buffer_w, int buffer_h, float scale, const VideoFrame* preview,
              bool new_preview, const VideoFrame* vertical = nullptr, bool new_vertical = false);

  // "GL_RENDERER (GL_VERSION)" of the context, for diagnostics.
  std::string description() const;

  // Copies the current framebuffer (top row first). For tests and the demo.
  Image read_pixels(int width, int height);

 private:
  GlRenderer();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::ui
