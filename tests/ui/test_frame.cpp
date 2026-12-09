// Layout invariants: bounds, overlap, scaling, focus, modality, privacy.

#include <set>

#include "ui_fixture.hpp"

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::testing;

namespace {

Frame frame_for(StudioRig& rig, Size size, float scale) {
  rig.window = size;
  rig.scale = scale;
  rig.redraw();
  return rig.frame;
}

// A busy state: sources, both outputs running, failures, long strings.
void busy(StudioRig& rig) {
  rig.fakes.screen.mode = FakeCapture::Mode::Succeed;
  rig.fakes.camera.mode = FakeCapture::Mode::Succeed;
  rig.fakes.microphone.mode = FakeCapture::Mode::Succeed;
  rig.fakes.recording.auto_start = true;
  rig.fakes.streaming.auto_live = true;
  rig.core.submit(SelectSource{SourceSlot::Screen, std::nullopt});
  rig.core.submit(SelectSource{SourceSlot::Camera, "cam"});
  rig.core.submit(SelectSource{SourceSlot::Microphone, "mic"});
  rig.core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  rig.pump();  // adapter completions are processed after the commands queued with them
  rig.core.submit(SetRecordingLocation{"/home/someone/Videos/a/very/long/path/for/the/recordings"});
  rig.core.submit(SetDestination{"rtmps://a-very-long-ingest-hostname.live-video.example.net:443/app", "k"});
  rig.core.submit(StartRecording{});
  rig.core.submit(StartStreaming{});
  rig.pump();
}

}  // namespace

OBSUNIX_TEST(controls_stay_inside_the_window_and_do_not_overlap) {
  for (Size size : {kMinWindow, Size{1280, 800}, Size{1920, 1080}, Size{2560, 1440}}) {
    for (bool busy_state : {false, true}) {
      StudioRig rig;
      if (busy_state) busy(rig);
      const auto f = frame_for(rig, size, 1.0f);
      const Rect window{0, 0, size.w, size.h};
      for (std::size_t i = 0; i < f.hits.size(); ++i) {
        CHECK(f.hits[i].rect.within(window));
        CHECK(f.hits[i].rect.w > 0 && f.hits[i].rect.h > 0);
        for (std::size_t j = i + 1; j < f.hits.size(); ++j) {
          if (f.hits[i].rect.intersects(f.hits[j].rect)) {
            std::fprintf(stderr, "  overlap %zu/%zu at %.0fx%.0f\n", i, j, size.w, size.h);
            CHECK(false);
          }
        }
      }
      CHECK(f.preview.w > 100 && f.preview.h > 100);
    }
  }
}

OBSUNIX_TEST(every_text_box_stays_inside_the_window) {
  StudioRig rig;
  busy(rig);
  const auto f = frame_for(rig, kMinWindow, 1.0f);
  const Rect window{0, 0, kMinWindow.w, kMinWindow.h};
  for (const auto& op : f.ops) {
    if (const auto* t = std::get_if<Text>(&op)) CHECK(t->box.within(window));
  }
}

OBSUNIX_TEST(long_strings_are_ellipsized_to_fit_their_box) {
  StudioRig rig;
  busy(rig);
  const auto f = frame_for(rig, kMinWindow, 1.0f);
  FixedMetrics m;
  for (const auto& op : f.ops) {
    if (const auto* t = std::get_if<Text>(&op)) {
      CHECK(m.width(t->text, t->size, t->bold) <= t->box.w + 0.01f);
    }
  }
}

OBSUNIX_TEST(layout_is_independent_of_the_display_scale) {
  // Same logical window at 1x, 1.5x and 2x: identical drawing, since the
  // renderer alone applies the scale.
  StudioRig rig;
  busy(rig);
  const auto base = frame_for(rig, {1280, 800}, 1.0f);
  for (float scale : {1.25f, 1.5f, 2.0f}) {
    const auto scaled = frame_for(rig, {1280, 800}, scale);
    CHECK_EQ(scaled.ops.size(), base.ops.size());
    CHECK(scaled.hits.size() == base.hits.size());
    for (std::size_t i = 0; i < std::min(base.hits.size(), scaled.hits.size()); ++i) {
      CHECK(base.hits[i].id == scaled.hits[i].id);
      CHECK(base.hits[i].rect == scaled.hits[i].rect);
    }
  }
}

OBSUNIX_TEST(a_larger_window_gives_the_extra_space_to_the_preview) {
  StudioRig rig;
  const auto small = frame_for(rig, kMinWindow, 1.0f);
  const auto big = frame_for(rig, {1920, 1080}, 1.0f);
  CHECK(big.preview.w > small.preview.w);
  CHECK(big.preview.h > small.preview.h);
}

OBSUNIX_TEST(the_preview_surface_is_drawn_only_when_there_is_something_to_show) {
  StudioRig rig;
  const auto has_surface = [](const Frame& f) {
    for (const auto& op : f.ops) {
      if (std::holds_alternative<PreviewSurface>(op)) return true;
    }
    return false;
  };
  rig.preview_present = true;
  rig.redraw();
  CHECK(!has_surface(rig.frame));  // empty scene: an empty state, not a stale frame
  CHECK(all_text(rig.frame).find("Nothing to show yet") != std::string::npos);

  rig.share_screen();
  rig.preview_present = false;
  rig.redraw();
  CHECK(!has_surface(rig.frame));
  CHECK(all_text(rig.frame).find("Waiting for the first frame") != std::string::npos);

  rig.preview_present = true;
  rig.redraw();
  CHECK(has_surface(rig.frame));
}

OBSUNIX_TEST(the_focused_control_gets_a_visible_ring) {
  StudioRig rig;
  const auto rings = [](const Frame& f) {
    int n = 0;
    for (const auto& op : f.ops) {
      if (const auto* s = std::get_if<StrokeRect>(&op)) n += s->color == Color{255, 120, 0, 255} && s->width == 2;
    }
    return n;
  };
  const int before = rings(rig.frame);
  rig.key(Key::Tab);
  CHECK(rings(rig.frame) > before);
}

OBSUNIX_TEST(the_menu_and_dialog_are_modal_layers) {
  StudioRig rig;
  rig.fakes.camera.available = {SourceDescriptor{SourceSlot::Camera, "c0", "Camera zero", {}, {}}};
  rig.click(control(Action::ChooseSource, static_cast<int>(SourceSlot::Camera)));
  rig.pump();
  REQUIRE(!rig.frame.hits.empty());
  for (const auto& h : rig.frame.hits) CHECK(h.id.action == Action::PickMenuItem);
  CHECK(all_text(rig.frame).find("Camera zero") != std::string::npos);
  for (const auto& h : rig.frame.hits) CHECK(h.rect.within({0, 0, rig.window.w, rig.window.h}));
}

OBSUNIX_TEST(the_stream_key_never_reaches_the_draw_list) {
  StudioRig rig;
  rig.click(control(Action::EditKey));
  rig.type("sk_live_do_not_show");
  const auto text = all_text(rig.frame);
  CHECK(text.find("sk_live") == std::string::npos);
  CHECK(text.find("\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2") != std::string::npos);
}

OBSUNIX_TEST(status_bar_shows_session_state_and_both_outputs_independently) {
  StudioRig rig;
  busy(rig);
  const auto text = all_text(rig.frame);
  CHECK(text.find("Live and recording") != std::string::npos);
  CHECK(text.find("Stop recording") != std::string::npos);
  CHECK(text.find("Stop streaming") != std::string::npos);
}

OBSUNIX_TEST(hit_ids_in_a_frame_are_unique) {
  StudioRig rig;
  busy(rig);
  std::set<std::pair<int, int>> seen;
  for (const auto& h : rig.frame.hits) {
    CHECK(seen.insert({static_cast<int>(h.id.action), h.id.arg}).second);
  }
}
