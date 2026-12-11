#include "layers.hpp"

#include <algorithm>
#include <cmath>

namespace obsunix::ui {
namespace {

// Whole per mille: keeps saved scenes readable and drags from emitting noise.
float quantize(float v) { return std::round(v * 1000.0f) / 1000.0f; }

float move_axis(float position, float size, float delta) {
  if (delta == 0) return position;
  const float keep = std::min(kKeepOnCanvas, size);
  return quantize(std::clamp(position + delta, keep - size, 1.0f - keep));
}

// Resizes one axis by dragging its low or high edge; the other edge stays.
void resize_axis(float& position, float& size, bool low_edge, float delta) {
  if (delta == 0) return;
  const float low = position;
  const float high = position + size;
  // Keeping the fixed edge, bound the size so the box stays valid and on canvas.
  if (low_edge) {
    const float edge = std::max(low, 0.0f) + delta;
    const float max_size = LayerRect::kMaxSize;
    const float min_size = std::max(LayerRect::kMinSize, high - (1.0f - LayerRect::kMinSize));
    size = quantize(std::clamp(high - edge, min_size, std::max(min_size, max_size)));
    position = quantize(high - size);
  } else {
    const float edge = std::min(high, 1.0f) + delta;
    const float min_size = std::max(LayerRect::kMinSize, LayerRect::kMinSize - low);
    size = quantize(std::clamp(edge - low, min_size, std::max(min_size, LayerRect::kMaxSize)));
  }
}

}  // namespace

Rect layer_box(const Rect& canvas, const LayerRect& r) {
  const float x0 = std::clamp(r.x, 0.0f, 1.0f);
  const float y0 = std::clamp(r.y, 0.0f, 1.0f);
  const float x1 = std::clamp(r.x + r.width, 0.0f, 1.0f);
  const float y1 = std::clamp(r.y + r.height, 0.0f, 1.0f);
  return {canvas.x + x0 * canvas.w, canvas.y + y0 * canvas.h, (x1 - x0) * canvas.w,
          (y1 - y0) * canvas.h};
}

std::optional<Handle> corner_at(const Rect& canvas, const LayerRect& rect, float x, float y) {
  const Rect box = layer_box(canvas, rect);
  // On a tiny box the corners would swallow the middle: shrink their reach.
  const float reach = std::clamp(std::min(box.w, box.h) / 3.0f, 3.0f, kHandleReach);
  const auto near = [&](float cx, float cy) {
    return std::fabs(x - cx) <= reach && std::fabs(y - cy) <= reach;
  };
  if (near(box.right(), box.bottom())) return Handle::BottomRight;
  if (near(box.x, box.y)) return Handle::TopLeft;
  if (near(box.right(), box.y)) return Handle::TopRight;
  if (near(box.x, box.bottom())) return Handle::BottomLeft;
  return std::nullopt;
}

std::optional<LayerHit> layer_under(const Rect& canvas, const std::array<Layer, 2>& layers,
                                    std::optional<SourceSlot> selected, float x, float y) {
  for (const auto& layer : layers) {
    if (!selected || layer.slot != *selected || !layer.visible) continue;
    if (const auto corner = corner_at(canvas, layer.rect, x, y)) {
      return LayerHit{layer.slot, *corner};
    }
  }
  for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
    if (it->visible && layer_box(canvas, it->rect).contains(x, y)) {
      return LayerHit{it->slot, Handle::Move};
    }
  }
  return std::nullopt;
}

LayerRect move_layer(const LayerRect& rect, float dx, float dy) {
  LayerRect out = rect;
  out.x = move_axis(rect.x, rect.width, dx);
  out.y = move_axis(rect.y, rect.height, dy);
  return is_valid(out) ? out : rect;
}

LayerRect resize_layer(const LayerRect& rect, Handle corner, float dx, float dy) {
  if (corner == Handle::None || corner == Handle::Move) return rect;
  const bool left = corner == Handle::TopLeft || corner == Handle::BottomLeft;
  const bool top = corner == Handle::TopLeft || corner == Handle::TopRight;
  LayerRect out = rect;
  resize_axis(out.x, out.width, left, dx);
  resize_axis(out.y, out.height, top, dy);
  return is_valid(out) ? out : rect;
}

LayerRect grow_layer(const LayerRect& rect, float dw, float dh) {
  const auto grow = [](float position, float size, float delta) {
    if (delta == 0) return size;
    const float min_size = std::max(LayerRect::kMinSize, LayerRect::kMinSize - position);
    return quantize(std::clamp(size + delta, min_size, std::max(min_size, LayerRect::kMaxSize)));
  };
  LayerRect out = rect;
  out.width = grow(rect.x, rect.width, dw);
  out.height = grow(rect.y, rect.height, dh);
  return is_valid(out) ? out : rect;
}

}  // namespace obsunix::ui
