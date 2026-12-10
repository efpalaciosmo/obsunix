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
  rig.core.submit(AddDestination{"A destination with a rather long name",
                                 "rtmps://a-very-long-ingest-hostname.live-video.example.net:443/app",
                                 "k", CanvasId::Horizontal});
  rig.core.submit(StartRecording{});
  rig.core.submit(StartBroadcast{});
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

OBSUNIX_TEST(each_canvas_shows_its_own_picture) {
  StudioRig rig;
  rig.share_screen();
  const auto sources = [&] {
    std::vector<int> out;
    for (const auto& op : rig.frame.ops) {
      if (const auto* p = std::get_if<PreviewSurface>(&op)) out.push_back(p->source);
    }
    return out;
  };
  rig.preview_present = true;
  rig.redraw();
  CHECK(sources() == std::vector<int>{0});
  rig.vertical_present = true;
  rig.redraw();
  CHECK(sources() == (std::vector<int>{0, 1}));

  // Canvas rectangles keep the canvas aspect, so a fraction maps one to one.
  CHECK(std::abs(rig.frame.preview.w / rig.frame.preview.h - 16.0f / 9.0f) < 0.02f);
  CHECK(std::abs(rig.frame.vertical_preview.w / rig.frame.vertical_preview.h - 9.0f / 16.0f) < 0.02f);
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
  rig.click(control(Action::AddDestination));
  rig.click(control(Action::FieldKey));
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
  CHECK(text.find("Stop broadcast") != std::string::npos);
}

OBSUNIX_TEST(long_lists_are_paged_and_stay_inside_the_window) {
  for (Size size : {kMinWindow, Size{1280, 800}}) {
    StudioRig rig;
    busy(rig);
    for (int i = 0; i < 20; ++i) rig.core.submit(CreateScene{"Scene number " + std::to_string(i)});
    for (int i = 0; i < 9; ++i) rig.add_destination("Destination " + std::to_string(i));
    const auto f = frame_for(rig, size, 1.0f);
    for (std::size_t i = 0; i < f.hits.size(); ++i) {
      CHECK(f.hits[i].rect.within({0, 0, size.w, size.h}));
      for (std::size_t j = i + 1; j < f.hits.size(); ++j) CHECK(!f.hits[i].rect.intersects(f.hits[j].rect));
    }
    // The active scene and the newest destination are on screen, and the others
    // are reachable through the pagers and the keyboard.
    CHECK(rig.has_hit(control(Action::SelectScene, rig.ctl.snapshot().scene.active)));
    CHECK(rig.has_hit(control(Action::ToggleDestination, rig.ctl.snapshot().destinations.back().id)));
    const auto first_scene = control(Action::SelectScene, rig.ctl.snapshot().scene.scenes.front().id);
    const auto first_destination =
        control(Action::ToggleDestination, rig.ctl.snapshot().destinations.front().id);
    CHECK(!rig.has_hit(first_scene));
    CHECK(!rig.has_hit(first_destination));
    rig.focus_on(first_scene);
    CHECK(rig.has_hit(first_scene));
    rig.focus_on(first_destination);
    CHECK(rig.has_hit(first_destination));
    // Page forward with the pointer until the last destination shows.
    const auto last = control(Action::ToggleDestination, rig.ctl.snapshot().destinations.back().id);
    for (int page = 0; page < 12 && !rig.has_hit(last); ++page) {
      std::int64_t next = -1;
      for (const auto& h : rig.frame.hits) {
        if (h.id.action == Action::ScrollDestinations) next = std::max(next, h.id.arg);
      }
      REQUIRE(next >= 0);
      rig.click(control(Action::ScrollDestinations, next));
    }
    CHECK(rig.has_hit(last));
  }
}

OBSUNIX_TEST(editors_and_prompts_are_modal_and_fit_the_smallest_window) {
  StudioRig rig;
  busy(rig);
  rig.window = kMinWindow;
  rig.redraw();
  const auto only = [&](std::initializer_list<Action> actions) {
    REQUIRE(!rig.frame.hits.empty());
    for (const auto& h : rig.frame.hits) {
      CHECK(std::find(actions.begin(), actions.end(), h.id.action) != actions.end());
      CHECK(h.rect.within({0, 0, kMinWindow.w, kMinWindow.h}));
    }
    for (const auto& id : focus_order(rig.ctl.view())) CHECK(rig.has_hit(id));
  };
  rig.click(control(Action::AddDestination));
  only({Action::DestinationService, Action::FieldDestinationName, Action::FieldEndpoint,
        Action::FieldKey, Action::DestinationCanvas, Action::SaveDestination,
        Action::CancelDestination});
  rig.key(Key::Escape);
  rig.click(control(Action::OpenVideo));
  only({Action::VideoResolution, Action::VideoFrameRate, Action::VideoBitrate, Action::CloseVideo});
  rig.key(Key::Escape);
  rig.click(control(Action::NewScene));
  only({Action::FieldSceneName, Action::ConfirmPrompt, Action::CancelPrompt});
}

OBSUNIX_TEST(hit_ids_in_a_frame_are_unique) {
  StudioRig rig;
  busy(rig);
  std::set<std::pair<int, std::int64_t>> seen;
  for (const auto& h : rig.frame.hits) {
    CHECK(seen.insert({static_cast<int>(h.id.action), h.id.arg}).second);
  }
}
