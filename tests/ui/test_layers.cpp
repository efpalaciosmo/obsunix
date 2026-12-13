// Editing layers: geometry, direct manipulation on the preview, keyboard
// control, and how often the core hears about it.

#include <cmath>

#include "ui_fixture.hpp"

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::testing;

namespace {

constexpr auto H = CanvasId::Horizontal;
constexpr auto V = CanvasId::Vertical;
constexpr auto kScreen = SourceSlot::Screen;
constexpr auto kCamera = SourceSlot::Camera;

bool near(float a, float b, float tolerance = 0.006f) { return std::fabs(a - b) <= tolerance; }

// A screen and camera with the corner preset: the camera sits bottom right.
void overlay(StudioRig& rig) {
  rig.share_screen();
  rig.open_camera();
  rig.core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  rig.pump();
  rig.sent.clear();
}

}  // namespace

OBSUNIX_TEST(layer_geometry_stays_valid) {
  const LayerRect box{0.5f, 0.5f, 0.25f, 0.25f};
  CHECK_EQ(move_layer(box, 0.1f, -0.2f), (LayerRect{0.6f, 0.3f, 0.25f, 0.25f}));
  // Thrown far away, part of it stays on the canvas.
  for (const float d : {-9.0f, 9.0f}) {
    const auto moved = move_layer(box, d, d);
    CHECK(is_valid(moved));
    CHECK_EQ(moved.width, box.width);
  }
  for (const auto corner : {Handle::TopLeft, Handle::TopRight, Handle::BottomLeft, Handle::BottomRight}) {
    for (const float d : {-9.0f, -0.3f, 0.3f, 9.0f}) {
      const auto resized = resize_layer(box, corner, d, d);
      CHECK(is_valid(resized));
    }
  }
  // The opposite corner stays where it was.
  const auto smaller = resize_layer(box, Handle::TopLeft, 0.05f, 0.05f);
  CHECK(near(smaller.x + smaller.width, 0.75f, 0.0015f));
  CHECK(near(smaller.y + smaller.height, 0.75f, 0.0015f));
  CHECK(near(smaller.width, 0.2f, 0.0015f));
  // An edge past the canvas is grabbed where it is seen.
  const auto wide = resize_layer({0.5f, 0.0f, 1.0f, 1.0f}, Handle::BottomRight, -0.1f, 0.0f);
  CHECK(near(wide.width, 0.4f, 0.0015f));
  CHECK(is_valid(grow_layer(box, -9.0f, 9.0f)));
}

OBSUNIX_TEST(corners_of_the_selected_layer_are_grabbed_before_layers) {
  const Rect canvas{100, 100, 400, 200};
  const auto preset = preset_canvas(Layout::ScreenWithCameraOverlay, H);
  const Rect camera = layer_box(canvas, preset.layers[1].rect);
  auto hit = layer_under(canvas, preset.layers, kCamera, camera.x + camera.w / 2, camera.y + camera.h / 2);
  REQUIRE(hit.has_value());
  CHECK(hit->slot == kCamera);
  CHECK(hit->handle == Handle::Move);
  hit = layer_under(canvas, preset.layers, kCamera, camera.x - 3, camera.y - 3);
  REQUIRE(hit.has_value());
  CHECK(hit->handle == Handle::TopLeft);
  hit = layer_under(canvas, preset.layers, std::nullopt, 150, 130);
  REQUIRE(hit.has_value());
  CHECK(hit->slot == kScreen);  // only the screen is there
  CHECK(!layer_under(canvas, preset.layers, std::nullopt, 50, 50).has_value());
}

OBSUNIX_TEST(dragging_a_layer_on_the_preview_moves_it) {
  StudioRig rig;
  overlay(rig);
  const auto start = rig.layer(H, kCamera).rect;
  rig.drag(H, start.x + 0.1f, start.y + 0.1f, start.x + 0.1f - 0.5f, start.y + 0.1f - 0.4f);
  const auto& rect = rig.layer(H, kCamera).rect;
  CHECK(near(rect.x, start.x - 0.5f));
  CHECK(near(rect.y, start.y - 0.4f));
  CHECK_EQ(rect.width, start.width);
  // Nothing else changed.
  CHECK_EQ(rig.layer(H, kScreen).rect, LayerRect{});
  CHECK_EQ(rig.layer(V, kCamera), preset_canvas(Layout::ScreenWithCameraOverlay, V).layer(kCamera));
}

OBSUNIX_TEST(dragging_a_corner_resizes_the_selected_layer) {
  StudioRig rig;
  overlay(rig);
  const auto start = rig.layer(H, kCamera).rect;
  rig.drag(H, start.x, start.y, start.x - 0.25f, start.y - 0.25f);  // top left corner
  const auto& rect = rig.layer(H, kCamera).rect;
  CHECK(near(rect.width, start.width + 0.25f));
  CHECK(near(rect.height, start.height + 0.25f));
  CHECK(near(rect.x + rect.width, start.x + start.width));
}

OBSUNIX_TEST(a_click_selects_without_moving) {
  StudioRig rig;
  overlay(rig);
  rig.press_at(H, 0.3f, 0.3f);
  rig.release_at(H, 0.3f, 0.3f);
  rig.pump();
  CHECK(rig.sent.empty());
  CHECK(rig.ctl.view().layers.rows[1].selected);  // the screen, bottom row
  CHECK(rig.ctl.focus() == control(Action::Canvas, H));
}

OBSUNIX_TEST(a_drag_sends_at_most_one_set_layer_per_pump) {
  StudioRig rig;
  overlay(rig);
  const auto start = rig.layer(H, kCamera).rect;
  const float x = start.x + 0.1f, y = start.y + 0.1f;
  rig.press_at(H, x, y);
  for (int i = 1; i <= 20; ++i) rig.move_at(H, x - 0.01f * static_cast<float>(i), y);
  CHECK_EQ(rig.count("SetLayer"), 1);  // twenty motions, one command
  // What the hand holds is shown, marked as pending.
  CHECK(near(rig.ctl.view().canvases[0].layers[1].rect.x, start.x - 0.2f));
  CHECK(rig.ctl.view().canvases[0].layers[1].pending);

  rig.pump();  // the first value lands; the newest one goes out
  CHECK_EQ(rig.count("SetLayer"), 2);
  CHECK(near(rig.ctl.view().canvases[0].layers[1].rect.x, start.x - 0.2f));  // no jump back
  rig.pump();
  CHECK_EQ(rig.count("SetLayer"), 2);  // nothing new to say
  CHECK(near(rig.layer(H, kCamera).rect.x, start.x - 0.2f));

  for (int i = 1; i <= 20; ++i) rig.move_at(H, x - 0.2f - 0.01f * static_cast<float>(i), y);
  CHECK_EQ(rig.count("SetLayer"), 3);
  rig.release_at(H, x - 0.45f, y);
  CHECK_EQ(rig.count("SetLayer"), 3);  // release does not jump the queue
  rig.pump();
  CHECK_EQ(rig.count("SetLayer"), 4);
  rig.pump();
  CHECK(near(rig.layer(H, kCamera).rect.x, start.x - 0.45f));
  CHECK(!rig.ctl.view().canvases[0].layers[1].pending);

  rig.ctl.take_dirty();
  rig.pump();
  rig.pump();
  CHECK_EQ(rig.count("SetLayer"), 4);
  CHECK(!rig.ctl.take_dirty());  // idle again: nothing to redraw

  rig.ctl.key_press({Key::Z, false, true});
  rig.pump();
  CHECK_EQ(rig.layer(H, kCamera).rect, start);
  rig.click(control(Action::RedoScene));
  rig.pump();
  CHECK(near(rig.layer(H, kCamera).rect.x, start.x - 0.45f));
}

OBSUNIX_TEST(escape_puts_a_dragged_layer_back) {
  StudioRig rig;
  overlay(rig);
  const auto start = rig.layer(H, kCamera).rect;
  rig.press_at(H, start.x + 0.1f, start.y + 0.1f);
  rig.move_at(H, 0.3f, 0.3f);
  rig.pump();
  rig.key(Key::Escape);
  rig.release_at(H, 0.3f, 0.3f);
  rig.pump();
  rig.pump();
  CHECK_EQ(rig.layer(H, kCamera).rect, start);
  rig.click(control(Action::UndoScene));
  rig.pump();
  CHECK_EQ(rig.scene().layout, Layout::ScreenOnly);  // no canceled drag in history
}

OBSUNIX_TEST(the_focused_preview_moves_and_resizes_with_the_arrows) {
  StudioRig rig;
  overlay(rig);
  rig.focus_on(control(Action::Canvas, V));
  CHECK(rig.ctl.view().layers.canvas == V);  // focusing a canvas edits it
  const auto start = rig.layer(V, kCamera).rect;

  // Two presses before the core runs accumulate instead of overwriting.
  rig.key(Key::Left);
  rig.key(Key::Left);
  rig.pump();
  rig.pump();
  CHECK(near(rig.layer(V, kCamera).rect.x, start.x - 0.02f, 0.0015f));
  rig.key(Key::Up, false);
  rig.pump();
  CHECK(near(rig.layer(V, kCamera).rect.y, start.y - 0.01f, 0.0015f));

  rig.ctl.key_press({Key::Right, true, false, false});  // Shift: wider
  rig.pump();
  CHECK(near(rig.layer(V, kCamera).rect.width, start.width + 0.01f, 0.0015f));
  rig.ctl.key_press({Key::Down, true, true, false});  // Ctrl+Shift: much taller
  rig.pump();
  CHECK(near(rig.layer(V, kCamera).rect.height, start.height + 0.05f, 0.0015f));
  CHECK_EQ(rig.layer(H, kCamera), preset_canvas(Layout::ScreenWithCameraOverlay, H).layer(kCamera));

  // Space chooses the other layer of the canvas.
  rig.key(Key::Space);
  rig.key(Key::Right);
  rig.pump();
  CHECK(near(rig.layer(V, kScreen).rect.x, 0.01f, 0.0015f));
}

OBSUNIX_TEST(the_layer_panel_hides_reorders_and_fills) {
  StudioRig rig;
  overlay(rig);
  rig.click(control(Action::ToggleLayer, kCamera));
  CHECK(rig.ctl.view().layers.rows[0].toggle.pending);
  CHECK(rig.ctl.view().layers.rows[0].toggle.active);  // confirmed value until the update
  rig.pump();
  CHECK(!rig.layer(H, kCamera).visible);
  CHECK(rig.layer(V, kCamera).visible);  // only the edited canvas
  rig.click(control(Action::ToggleLayer, kCamera));
  rig.pump();
  CHECK(rig.layer(H, kCamera).visible);

  CHECK(rig.ctl.view().layers.rows[0].slot == kCamera);  // top first
  rig.click(control(Action::SwapLayers, kCamera));
  rig.pump();
  CHECK(rig.scene().canvas(H).layers[1].slot == kScreen);
  CHECK(rig.ctl.view().layers.rows[0].slot == kScreen);
  rig.click(control(Action::SwapLayers, kCamera));
  rig.pump();
  CHECK(rig.scene().canvas(H).layers[1].slot == kCamera);

  rig.click(control(Action::SelectLayer, kCamera));
  rig.click(control(Action::FillLayer));
  rig.pump();
  CHECK_EQ(rig.layer(H, kCamera).rect, LayerRect{});
  CHECK(!rig.ctl.view().layers.fill.enabled);

  rig.click(control(Action::EditCanvas, V));
  CHECK(rig.ctl.view().layers.canvas == V);
  CHECK(rig.ctl.view().canvases[1].editing);
}

OBSUNIX_TEST(without_any_source_the_boxes_can_still_be_edited) {
  StudioRig rig;
  rig.click(control(Action::ToggleLayer, kCamera));
  rig.pump();
  CHECK(rig.layer(H, kCamera).visible);
  CHECK(all_text(rig.frame).find("Not selected") != std::string::npos);
  rig.click(control(Action::SelectLayer, kCamera));
  rig.drag(H, 0.5f, 0.5f, 0.7f, 0.6f);
  CHECK(near(rig.layer(H, kCamera).rect.x, 0.2f));
  CHECK(near(rig.layer(H, kCamera).rect.y, 0.1f));
}

OBSUNIX_TEST(the_cursor_follows_what_a_press_would_grab) {
  StudioRig rig;
  overlay(rig);
  const auto start = rig.layer(H, kCamera).rect;
  rig.move_at(H, start.x + 0.1f, start.y + 0.1f);
  CHECK(rig.ctl.cursor() == CursorShape::Move);
  rig.move_at(H, start.x, start.y);
  CHECK(rig.ctl.cursor() == CursorShape::ResizeTopLeft);
  const auto r = rig.rect_of(control(Action::ToggleMute));
  rig.ctl.pointer_motion(r.x + 2, r.y + 2);
  CHECK(rig.ctl.cursor() == CursorShape::Pointer);
}

OBSUNIX_TEST(dropping_a_source_swaps_only_the_edited_canvas_once) {
  StudioRig rig;
  overlay(rig);
  rig.click(control(Action::EditCanvas, V));
  const auto camera = rig.rect_of(control(Action::SelectLayer, kCamera));
  const auto screen = rig.rect_of(control(Action::ChooseSource, kScreen));
  const auto drag = [&] {
    rig.ctl.pointer_press(camera.x + 8, camera.y + 8);
    rig.ctl.pointer_motion(screen.x + 8, screen.y + 8);
    CHECK(rig.ctl.view().workspace.can_drop);
    CHECK(rig.ctl.cursor() == CursorShape::Move);
    CHECK(rig.sent.empty());
  };
  drag();
  rig.key(Key::Escape);
  rig.ctl.pointer_release(screen.x + 8, screen.y + 8);
  CHECK(rig.sent.empty());
  drag();
  rig.ctl.pointer_release(0, 0);
  CHECK(rig.sent.empty());
  drag();
  rig.ctl.pointer_release(screen.x + 8, screen.y + 8);
  REQUIRE_EQ(rig.sent.size(), 1u);
  CHECK_EQ(rig.sent[0], "SetLayerOnTop");
  CHECK(rig.scene().canvas(V).layers[1].slot == kCamera);
  rig.pump();
  CHECK(rig.scene().canvas(H).layers[1].slot == kCamera);
  CHECK(rig.scene().canvas(V).layers[1].slot == kScreen);
  rig.click(control(Action::UndoScene));
  rig.pump();
  CHECK(rig.scene().canvas(V).layers[1].slot == kCamera);
}
