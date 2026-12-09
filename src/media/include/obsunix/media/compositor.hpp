#pragma once

// Scene composition: layout geometry and a software compositor. No GStreamer,
// Wayland, or EGL types appear here; the compositor works on the shared
// VideoFrame values and produces one packed BGRA frame that the engine hands
// to both the preview and the encoder.

#include <cstdint>
#include <optional>
#include <vector>

#include "obsunix/media.hpp"
#include "obsunix/types.hpp"

namespace obsunix::media {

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
  bool operator==(const Placement&) const = default;
};

// Picture-in-picture geometry, as fractions of the canvas.
inline constexpr double kOverlayWidthFraction = 0.25;
inline constexpr double kOverlayMaxHeightFraction = 0.40;
inline constexpr double kOverlayMarginFraction = 0.02;  // of canvas width

// Which sources appear where, bottom layer first. `screen` and `camera` are the
// sizes of the frames currently available (unset when the source has no
// frame). Rules (README "Scene layout and preview"):
//   ScreenOnly               screen, fitted and centered; empty if no screen.
//   CameraOnly               camera, fitted and centered; empty if no camera.
//   ScreenWithCameraOverlay  screen fitted; camera inset at the bottom right.
//                            Without a camera the screen stays visible; without
//                            a screen an available camera fills the canvas.
// Sources keep their aspect ratio (letterboxed on black). An empty result means
// the layout has no available video and the canvas stays black.
std::vector<Placement> plan_layout(Size canvas, Layout layout,
                                   std::optional<Size> screen,
                                   std::optional<Size> camera);

// True when planes and storage are consistent for the frame's format and size,
// so every pixel the compositor reads lies inside the storage.
bool is_valid_frame(const VideoFrame& frame) noexcept;

// Composes frames onto a fixed canvas. Not thread-safe; the engine owns one.
//
// Frame format assumptions: Bgra8/Rgba8 alpha is ignored (capture backends
// often leave it undefined), YUV input is BT.709 limited range. Downscaling
// averages up to 3x3 samples per output pixel; upscaling is bilinear.
class Compositor {
 public:
  Compositor(std::uint32_t width, std::uint32_t height);

  Size canvas() const noexcept { return canvas_; }

  // Returns a new tightly packed Bgra8 frame. Null or invalid inputs count as
  // unavailable. The result is black when the layout has no available video.
  VideoFrame compose(Layout layout, const VideoFrame* screen,
                     const VideoFrame* camera, MediaTime pts) const;

 private:
  Size canvas_;
};

}  // namespace obsunix::media
