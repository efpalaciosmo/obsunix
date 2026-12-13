#pragma once

// A real core wired to fake adapters, with the studio controller subscribed.
// Submitted commands are logged by name so tests can assert exactly which
// commands a gesture produced.

#include <string>
#include <vector>

#include "controller.hpp"
#include "frame.hpp"
#include "layers.hpp"
#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/mini_test.hpp"

namespace obsunix::ui::testing {

using namespace obsunix::testing;

struct StudioRig {
  FakeBackends fakes;
  Core core;
  std::vector<std::string> sent;  // command names, in submit order
  StudioController ctl;
  FixedMetrics metrics;
  Size window{1280, 800};
  float scale = 1.0f;
  bool preview_present = false;
  bool vertical_present = false;
  Frame frame;

  explicit StudioRig(StudioHooks hooks = {})
      : core(fakes.adapters(), fakes.clock),
        ctl(
            [this](Command c) {
              sent.emplace_back(command_name(c));
              return core.submit(std::move(c));
            },
            fakes.clock, std::move(hooks)) {
    core.subscribe(ctl);
    redraw();
  }

  // Pump the core, settle the controller, and rebuild the frame, as the shell does.
  void pump() {
    core.pump();
    ctl.settle();
    redraw();
  }

  void redraw() {
    const auto view = ctl.view();
    frame = build_frame({view, window, scale, metrics, ctl.focus(), ctl.hover(), preview_present,
                         vertical_present});
    ctl.set_hits(frame.hits, window);
  }

  const Rect& rect_of(ControlId id) const {
    for (const auto& h : frame.hits) {
      if (h.id == id) return h.rect;
    }
    static const Rect none{};
    return none;
  }
  bool has_hit(ControlId id) const {
    for (const auto& h : frame.hits) {
      if (h.id == id) return true;
    }
    return false;
  }

  // Click the center of a control and pump, like a user would.
  void click(ControlId id) {
    REQUIRE(has_hit(id));
    const auto r = rect_of(id);
    ctl.pointer_press(r.x + r.w / 2, r.y + r.h / 2);
    ctl.pointer_release(r.x + r.w / 2, r.y + r.h / 2);
    redraw();
  }

  void key(Key k, bool shift = false) {
    ctl.key_press({k, shift, false, false});
    redraw();
  }
  void type(std::string_view s) {
    ctl.text_input(s);
    redraw();
  }

  // Convenience scenarios.
  void share_screen() {
    fakes.screen.mode = FakeCapture::Mode::Succeed;
    ctl.set_hits(frame.hits, window);
    click(control(Action::ChooseSource, static_cast<int>(SourceSlot::Screen)));
    pump();
  }

  void open_camera() {
    fakes.camera.mode = FakeCapture::Mode::Succeed;
    core.submit(SelectSource{SourceSlot::Camera, "cam"});
    pump();
  }
  void open_microphone() {
    fakes.microphone.mode = FakeCapture::Mode::Succeed;
    core.submit(SelectSource{SourceSlot::Microphone, "mic"});
    pump();
  }
  DestinationId add_destination(const std::string& name, CanvasId canvas = CanvasId::Horizontal,
                                const std::string& key = "key") {
    core.submit(AddDestination{name, "rtmp://127.0.0.1/live", key, canvas});
    pump();
    return ctl.snapshot().destinations.back().id;
  }
  const DestinationState& destination(DestinationId id) const {
    const auto* d = ctl.snapshot().destination(id);
    REQUIRE(d != nullptr);
    return *d;
  }
  const Scene& scene() const { return *ctl.snapshot().scene.active_scene(); }
  const Layer& layer(CanvasId canvas, SourceSlot slot) const { return scene().canvas(canvas).layer(slot); }

  // A point of a canvas on screen, from canvas fractions.
  std::pair<float, float> at(CanvasId canvas, float fx, float fy) const {
    const Rect area = rect_of(control(Action::Canvas, canvas)).inset(kCanvasHitMargin);
    return {area.x + fx * area.w, area.y + fy * area.h};
  }
  void press_at(CanvasId canvas, float fx, float fy) {
    const auto [x, y] = at(canvas, fx, fy);
    ctl.pointer_press(x, y);
    redraw();
  }
  void move_at(CanvasId canvas, float fx, float fy) {
    const auto [x, y] = at(canvas, fx, fy);
    ctl.pointer_motion(x, y);
    redraw();
  }
  void release_at(CanvasId canvas, float fx, float fy) {
    const auto [x, y] = at(canvas, fx, fy);
    ctl.pointer_release(x, y);
    redraw();
  }
  // A whole drag, pumped until the core has the result.
  void drag(CanvasId canvas, float fx0, float fy0, float fx1, float fy1) {
    press_at(canvas, fx0, fy0);
    move_at(canvas, fx1, fy1);
    release_at(canvas, fx1, fy1);
    pump();
    pump();
  }
  // Tab until the control has focus.
  void focus_on(ControlId id) {
    for (int i = 0; i < 200 && ctl.focus() != id; ++i) key(Key::Tab);
    REQUIRE(ctl.focus() == id);
  }

  int count(std::string_view name) const {
    int n = 0;
    for (const auto& s : sent) n += s == name;
    return n;
  }
};

// Every string the frame draws, joined; for checking what the user can read.
inline std::string all_text(const Frame& frame) {
  std::string out;
  for (const auto& op : frame.ops) {
    if (const auto* t = std::get_if<Text>(&op)) {
      out += t->text;
      out += '\n';
    }
  }
  return out;
}

}  // namespace obsunix::ui::testing
