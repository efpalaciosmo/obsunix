#pragma once

// Geometry of editing a layer on a canvas: where its box is on screen, what is
// under the pointer, and how a drag or a key nudge changes it. Pure, so direct
// manipulation is testable without a window.
//
// `canvas` rectangles are where a canvas is drawn, in logical pixels; layer
// rectangles are fractions of it (obsunix::LayerRect).

#include <array>
#include <cstdint>
#include <optional>

#include "draw.hpp"
#include "obsunix/scene.hpp"

namespace obsunix::ui {

enum class Handle : std::uint8_t { None, Move, TopLeft, TopRight, BottomLeft, BottomRight };

// The preview's hit region extends this far past the canvas, so a handle that
// sits on the canvas edge can be grabbed from both sides.
inline constexpr float kCanvasHitMargin = 6;
inline constexpr float kHandleSize = 9;   // drawn
inline constexpr float kHandleReach = 8;  // grabbable distance from a corner
// A press has to travel this far before it moves anything.
inline constexpr float kDragThreshold = 3;
// Part of a moved layer that always stays on the canvas, as a canvas fraction.
inline constexpr float kKeepOnCanvas = 0.05f;

// The part of the layer's box that lies on the canvas, in logical pixels. Empty
// if none of it does.
Rect layer_box(const Rect& canvas, const LayerRect& rect);

struct LayerHit {
  SourceSlot slot = SourceSlot::Screen;
  Handle handle = Handle::Move;
};

// The corner handle of this box under the pointer, if any.
std::optional<Handle> corner_at(const Rect& canvas, const LayerRect& rect, float x, float y);

// What a press at (x, y) grabs: a corner of the selected layer first, then the
// topmost visible layer under the pointer. `layers` is bottom first.
std::optional<LayerHit> layer_under(const Rect& canvas, const std::array<Layer, 2>& layers,
                                    std::optional<SourceSlot> selected, float x, float y);

// Moves by canvas fractions, keeping part of the layer on the canvas.
LayerRect move_layer(const LayerRect& rect, float dx, float dy);

// Drags one corner by canvas fractions. An edge that was past the canvas is
// grabbed where it is seen. The result is always valid for the core.
LayerRect resize_layer(const LayerRect& rect, Handle corner, float dx, float dy);

// Keyboard resize: changes the size by canvas fractions, keeping the top left.
LayerRect grow_layer(const LayerRect& rect, float dw, float dh);

}  // namespace obsunix::ui
