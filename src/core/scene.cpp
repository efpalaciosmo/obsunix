#include "obsunix/scene.hpp"

#include <cmath>

namespace obsunix {

bool is_valid(const LayerRect& r) noexcept {
  const auto size_ok = [](float v) {
    return v >= LayerRect::kMinSize && v <= LayerRect::kMaxSize;
  };
  // Comparisons with NaN are false, so a NaN anywhere is rejected.
  return std::isfinite(r.x) && std::isfinite(r.y) && size_ok(r.width) && size_ok(r.height) &&
         r.x < 1.0f && r.y < 1.0f && r.x + r.width > 0.0f && r.y + r.height > 0.0f;
}

CanvasScene preset_canvas(Layout layout, CanvasId canvas) noexcept {
  const LayerRect full{};
  CanvasScene out;
  switch (layout) {
    case Layout::ScreenOnly:
      out.layers = {Layer{SourceSlot::Screen, full, true}, Layer{SourceSlot::Camera, full, false}};
      break;
    case Layout::CameraOnly:
      out.layers = {Layer{SourceSlot::Screen, full, false}, Layer{SourceSlot::Camera, full, true}};
      break;
    case Layout::ScreenWithCameraOverlay: {
      // Camera inset at the bottom right, with the same margin on both edges.
      const auto size = canvas_size(canvas);
      const float scale = canvas == CanvasId::Horizontal ? 0.25f : 0.45f;
      const float margin = 0.02f;
      const float margin_y =
          margin * static_cast<float>(size.width) / static_cast<float>(size.height);
      // A 16:9 box in pixels on either canvas.
      const float height = scale * static_cast<float>(size.width) * 9.0f / 16.0f /
                           static_cast<float>(size.height);
      const LayerRect inset{1.0f - scale - margin, 1.0f - height - margin_y, scale, height};
      out.layers = {Layer{SourceSlot::Screen, full, true}, Layer{SourceSlot::Camera, inset, true}};
      break;
    }
  }
  return out;
}

OverlayBox default_overlay_box(OverlayKind kind, CanvasId canvas) noexcept {
  const bool wide = canvas == CanvasId::Horizontal;
  if (kind == OverlayKind::Text) {  // a band along the lower part
    return {wide ? LayerRect{0.05f, 0.82f, 0.9f, 0.12f} : LayerRect{0.05f, 0.78f, 0.9f, 0.07f}, true};
  }
  // A corner for a logo: top right.
  return {wide ? LayerRect{0.78f, 0.04f, 0.18f, 0.18f} : LayerRect{0.64f, 0.03f, 0.32f, 0.16f}, true};
}

void apply_preset(Scene& scene, Layout layout) noexcept {
  scene.layout = layout;
  for (auto canvas : kAllCanvases) scene.canvas(canvas) = preset_canvas(layout, canvas);
}

}  // namespace obsunix
