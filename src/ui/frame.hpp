#pragma once

// Lays the studio out and describes it as a DrawList plus the hit regions of
// its controls. Pure function of (view, window size, scale, palette, input): no
// state, no GL, no Wayland. Coordinates are logical pixels; the renderer
// multiplies by `scale`.

#include <optional>

#include "draw.hpp"
#include "model.hpp"
#include "text.hpp"
#include "theme.hpp"

namespace obsunix::ui {

// Smallest window the layout is designed for. The shell announces it as the
// toplevel minimum size.
// Fits half of a 1920-wide output in a tiling compositor.
inline constexpr Size kMinWindow{940, 660};

struct FrameInputs {
  const StudioView& view;
  Size size;           // logical pixels
  float scale = 1.0f;  // device pixels per logical pixel
  const TextMetrics& metrics;
  std::optional<ControlId> focus;
  std::optional<ControlId> hover;
  bool preview_present = false;           // the shell has a horizontal preview frame
  bool vertical_preview_present = false;  // and a vertical one
  bool show_tooltip = false;
  const theme::Palette& palette = theme::kDefault;
};

struct Frame {
  DrawList ops;
  std::vector<Hit> hits;  // topmost last; modal layers contain only their own controls
  Rect preview;           // where the horizontal canvas is drawn
  Rect vertical_preview;  // and the vertical one
};

Frame build_frame(const FrameInputs& in);

}  // namespace obsunix::ui
