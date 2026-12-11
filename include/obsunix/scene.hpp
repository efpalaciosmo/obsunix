#pragma once

// Saved scenes. A scene places the two video sources, and its own text and image
// overlays, independently on each canvas; the captures themselves (SourceSlot) are shared by every scene.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "obsunix/ids.hpp"
#include "obsunix/types.hpp"

namespace obsunix {

// A box on a canvas, in fractions of the canvas (0,0 is the top left). The
// source keeps its aspect ratio, fitted and centered inside the box. The box may
// extend past the canvas; what falls outside is clipped.
struct LayerRect {
  static constexpr float kMinSize = 0.02f;
  static constexpr float kMaxSize = 4.0f;

  float x = 0.0f;
  float y = 0.0f;
  float width = 1.0f;
  float height = 1.0f;

  bool operator==(const LayerRect&) const = default;
};

// True for finite values with the size in [kMinSize, kMaxSize] and the box
// overlapping the canvas.
bool is_valid(const LayerRect& rect) noexcept;

struct Layer {
  SourceSlot slot = SourceSlot::Screen;  // Screen or Camera
  LayerRect rect;
  bool visible = true;

  bool operator==(const Layer&) const = default;
};

// The video layers of one canvas, bottom first. Always holds the screen and the
// camera exactly once; reordering swaps them.
struct CanvasScene {
  std::array<Layer, 2> layers{Layer{SourceSlot::Screen, {}, true},
                              Layer{SourceSlot::Camera, {}, false}};

  // The layer of a video slot (Screen or Camera).
  const Layer& layer(SourceSlot slot) const noexcept {
    return layers[0].slot == slot ? layers[0] : layers[1];
  }
  Layer& layer(SourceSlot slot) noexcept {
    return layers[0].slot == slot ? layers[0] : layers[1];
  }

  bool operator==(const CanvasScene&) const = default;
};

// ------------------------------------------------------------ overlays ----

enum class OverlayKind : std::uint8_t { Text, Image };
enum class TextColor : std::uint8_t { White, Orange, Black };

inline constexpr std::array<TextColor, 3> kTextColors{TextColor::White, TextColor::Orange,
                                                      TextColor::Black};
inline constexpr std::size_t kMaxOverlays = 16;     // per scene
inline constexpr std::size_t kMaxOverlayText = 500;  // bytes of UTF-8, or of a path

// Where an overlay sits on one canvas. Like a source, its picture keeps its
// aspect ratio, fitted and centered inside the box.
struct OverlayBox {
  LayerRect rect;
  bool visible = true;

  bool operator==(const OverlayBox&) const = default;
};

// Something the studio draws itself, above the screen and the camera. Text is
// sized to fill its box.
struct Overlay {
  OverlayId id;
  OverlayKind kind = OverlayKind::Text;
  std::string content;  // the text, or the image file's path
  TextColor color = TextColor::White;  // text only
  bool backdrop = true;                // text only: a plate behind it
  std::array<OverlayBox, 2> canvases;  // indexed by canvas_index()

  const OverlayBox& box(CanvasId id_) const noexcept { return canvases[canvas_index(id_)]; }
  OverlayBox& box(CanvasId id_) noexcept { return canvases[canvas_index(id_)]; }

  bool operator==(const Overlay&) const = default;
};

// Where a new overlay of this kind is put.
OverlayBox default_overlay_box(OverlayKind kind, CanvasId canvas) noexcept;

struct Scene {
  SceneId id;
  std::string name;
  Layout layout = Layout::ScreenOnly;  // preset last applied; layers are authoritative
  std::array<CanvasScene, 2> canvases;  // indexed by canvas_index()
  std::vector<Overlay> overlays;        // bottom first; presets keep them

  const Overlay* overlay(OverlayId id_) const noexcept {
    for (const auto& o : overlays) {
      if (o.id == id_) return &o;
    }
    return nullptr;
  }
  Overlay* overlay(OverlayId id_) noexcept {
    for (auto& o : overlays) {
      if (o.id == id_) return &o;
    }
    return nullptr;
  }

  const CanvasScene& canvas(CanvasId id_) const noexcept { return canvases[canvas_index(id_)]; }
  CanvasScene& canvas(CanvasId id_) noexcept { return canvases[canvas_index(id_)]; }

  bool operator==(const Scene&) const = default;
};

// The geometry a layout preset stands for.
CanvasScene preset_canvas(Layout layout, CanvasId canvas) noexcept;

// Sets the preset on both canvases.
void apply_preset(Scene& scene, Layout layout) noexcept;

}  // namespace obsunix
