#pragma once

// Lays the studio out and describes it as a DrawList plus the hit regions of
// its controls. Pure function of (view, window size, scale, focus, hover): no
// state, no GL, no Wayland. Coordinates are logical pixels; the renderer
// multiplies by `scale`.

#include <optional>

#include "draw.hpp"
#include "model.hpp"
#include "text.hpp"

namespace obsunix::ui {

// Smallest window the layout is designed for. The shell announces it as the
// toplevel minimum size.
inline constexpr Size kMinWindow{1080, 660};

struct FrameInputs {
  const StudioView& view;
  Size size;           // logical pixels
  float scale = 1.0f;  // device pixels per logical pixel
  const TextMetrics& metrics;
  std::optional<ControlId> focus;
  std::optional<ControlId> hover;
  bool preview_present = false;  // the shell has a preview frame to draw
};

struct Frame {
  DrawList ops;
  std::vector<Hit> hits;  // topmost last; modal layers contain only their own controls
  Rect preview;           // where the preview picture goes
};

Frame build_frame(const FrameInputs& in);

}  // namespace obsunix::ui
