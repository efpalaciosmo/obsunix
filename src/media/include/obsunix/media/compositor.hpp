#pragma once

// Scene composition: layer geometry and a software compositor. No GStreamer,
// Wayland, or EGL types appear here; the compositor works on the shared
// VideoFrame values and produces one packed BGRA frame per canvas that the
// engine hands to both that canvas's preview and its encoder.

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "obsunix/media.hpp"
#include "obsunix/scene.hpp"
#include "obsunix/types.hpp"

namespace obsunix::media {

class OutputPool;

struct Size {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool operator==(const Size&) const = default;
};

struct Rect {
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool operator==(const Rect&) const = default;
};

struct Placement {
  SourceSlot slot = SourceSlot::Screen;
  Rect destination;  // on the canvas
  // Set for an overlay (`slot` is then unused): premultiplied BGRA of exactly
  // the destination's size, packed.
  std::shared_ptr<const FrameStorage> overlay;
  bool operator==(const Placement&) const = default;
};

// Draws the picture of an overlay.
class OverlayRasterizer {
 public:
  virtual ~OverlayRasterizer() = default;
  // The overlay as a packed Bgra8 frame with premultiplied alpha, its aspect
  // kept and no larger than `box`. Empty when it cannot be drawn (a missing or
  // unreadable image).
  virtual std::optional<VideoFrame> render(const Overlay& overlay, Size box) = 0;
};

// The size in canvas pixels of a layer or overlay box.
Size box_size(Size canvas, const LayerRect& rect);

// Adds an overlay's picture above what `plan` already holds, centered in its
// box. Nothing is added when it misses the canvas.
void place_overlay(std::vector<Placement>& plan, Size canvas, const LayerRect& rect,
                   const VideoFrame& picture);

// Where the visible layers of one canvas land, bottom layer first. `screen` and
// `camera` are the sizes of the frames currently available (unset when the
// source has no frame).
//
// A source is fitted, aspect kept, and centered inside its layer's box (canvas
// fractions). `destination` is that fitted rectangle in canvas pixels; it may
// extend past the canvas, where it is clipped. Hidden layers, sources without a
// frame, invalid boxes, and pictures that miss the canvas entirely are left out:
// there is no fallback that moves or enlarges another layer. An empty result is
// a black canvas.
std::vector<Placement> plan_canvas(Size canvas, const CanvasScene& scene,
                                   std::optional<Size> screen,
                                   std::optional<Size> camera);

// True when planes and storage are consistent for the frame's format and size,
// so every pixel the compositor reads lies inside the storage.
bool is_valid_frame(const VideoFrame& frame) noexcept;

// Composes frames onto a fixed canvas. Not thread-safe; the engine owns one per
// canvas.
//
// Frame format assumptions: Bgra8/Rgba8 alpha is ignored (capture backends
// often leave it undefined), YUV input is BT.709 limited range. Downscaling
// averages up to 3x3 samples per output pixel; upscaling is bilinear.
class Compositor {
 public:
  Compositor(std::uint32_t width, std::uint32_t height);

  Size canvas() const noexcept { return canvas_; }

  // Returns a new tightly packed Bgra8 frame. Null or invalid inputs count as
  // unavailable. The result is black where no layer draws.
  VideoFrame compose(const CanvasScene& scene, const VideoFrame* screen,
                     const VideoFrame* camera, MediaTime pts) const;
  // The same for a plan made by plan_canvas() from these frames' sizes. A
  // placement whose frame is missing or invalid draws nothing.
  VideoFrame compose(const std::vector<Placement>& plan, const VideoFrame* screen,
                     const VideoFrame* camera, MediaTime pts) const;

 private:
  Size canvas_;
  std::shared_ptr<OutputPool> pool_;
};

}  // namespace obsunix::media
