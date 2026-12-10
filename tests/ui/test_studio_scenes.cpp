// The studio's acceptance script, driven by clicks and keys against the real
// core with fake adapters: prepare two scenes, switch between them during a
// recording, and manage three destinations.

#include <string>

#include "ui_fixture.hpp"

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::testing;

namespace {

constexpr auto H = CanvasId::Horizontal;
constexpr auto V = CanvasId::Vertical;
constexpr auto kScreen = SourceSlot::Screen;
constexpr auto kCamera = SourceSlot::Camera;

bool shows(const StudioRig& rig, std::string_view text) {
  return all_text(rig.frame).find(text) != std::string::npos;
}

// Renames through the dialog, clearing the prefilled name.
void rename_active(StudioRig& rig, const std::string& name) {
  rig.click(control(Action::RenameScene));
  rig.ctl.key_press({Key::Backspace, false, true, false});
  rig.type(name);
  rig.key(Key::Enter);
  rig.pump();
}

// Fills the destination editor and confirms it.
void add_through_editor(StudioRig& rig, const std::string& name, const std::string& url,
                        const std::string& key, CanvasId canvas) {
  rig.click(control(Action::AddDestination));
  rig.type(name);
  rig.click(control(Action::FieldEndpoint));
  rig.type(url);
  rig.click(control(Action::FieldKey));
  rig.type(key);
  CHECK(!shows(rig, key));
  rig.click(control(Action::DestinationCanvas, canvas));
  rig.click(control(Action::SaveDestination));
  rig.pump();
}

}  // namespace

OBSUNIX_TEST(two_scenes_a_recording_and_three_destinations) {
  StudioRig rig;
  rig.share_screen();
  rig.open_camera();
  rig.open_microphone();
  rig.fakes.recording.auto_start = true;

  // ---- "Empezamos pronto": the camera alone, shrunk and centered ----
  const auto soon = rig.ctl.snapshot().scene.active;
  rename_active(rig, "Empezamos pronto");
  rig.click(control(Action::SetLayout, Layout::CameraOnly));
  rig.pump();
  rig.click(control(Action::SelectLayer, kCamera));
  rig.drag(H, 0.999f, 0.999f, 0.6f, 0.6f);  // bottom right corner inwards
  rig.drag(H, 0.3f, 0.3f, 0.5f, 0.5f);      // then to the middle

  // ---- "En directo": screen with the camera, stacked on vertical ----
  rig.click(control(Action::DuplicateScene));
  rig.type("En directo");
  rig.click(control(Action::ConfirmPrompt));
  rig.pump();
  const auto live = rig.ctl.snapshot().scene.active;
  REQUIRE(live != soon);
  rig.click(control(Action::SetLayout, Layout::ScreenWithCameraOverlay));
  rig.pump();
  const auto corner = rig.layer(H, kCamera).rect;
  rig.drag(H, corner.x + 0.1f, corner.y + 0.1f, 0.12f, 0.12f);  // camera to the top left
  rig.click(control(Action::EditCanvas, V));
  rig.click(control(Action::SelectLayer, kScreen));
  rig.focus_on(control(Action::Canvas, V));
  for (int i = 0; i < 6; ++i) {
    rig.ctl.key_press({Key::Up, true, true, false});  // shorter by 30%
    rig.pump();
  }

  REQUIRE_EQ(rig.ctl.snapshot().scene.scenes.size(), 2u);
  CHECK_EQ(rig.ctl.snapshot().scene.find(soon)->name, "Empezamos pronto");
  CHECK_EQ(rig.ctl.snapshot().scene.find(live)->name, "En directo");
  const Scene soon_scene = *rig.ctl.snapshot().scene.find(soon);
  const Scene live_scene = *rig.ctl.snapshot().scene.find(live);
  CHECK(!soon_scene.canvas(H).layer(kScreen).visible);
  CHECK(soon_scene.canvas(H).layer(kCamera).visible);
  CHECK(soon_scene.canvas(H).layer(kCamera).rect.width < 0.7f);
  CHECK(soon_scene.canvas(H).layer(kCamera).rect.x > 0.1f);
  CHECK(live_scene.canvas(H).layer(kScreen).visible);
  CHECK(live_scene.canvas(H).layer(kCamera).rect.x < 0.2f);
  CHECK(live_scene.canvas(V).layer(kScreen).rect.height < 0.75f);
  CHECK_EQ(soon_scene.canvas(V), preset_canvas(Layout::CameraOnly, V));

  // ---- switching and editing during a recording ----
  rig.click(control(Action::EditCanvas, H));
  rig.click(control(Action::EditLocation));
  rig.type("/videos");
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  REQUIRE(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);

  rig.click(control(Action::SelectScene, soon));
  CHECK(rig.ctl.view().scenes.rows[0].pending);
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().scene.active, soon);
  CHECK(rig.ctl.view().canvases[0].caption == "Viewers see the camera");
  rig.focus_on(control(Action::SelectScene, soon));  // and back by keyboard
  rig.key(Key::Down);
  rig.key(Key::Enter);
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().scene.active, live);
  rig.drag(H, 0.5f, 0.5f, 0.52f, 0.5f);  // edit the screen while recording
  CHECK(rig.layer(H, kScreen).rect.x > 0.0f);
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);
  CHECK_EQ(rig.fakes.recording.starts.size(), 1u);
  CHECK(rig.fakes.recording.stops.empty());

  // ---- three destinations ----
  add_through_editor(rig, "Twitch", "rtmps://live.twitch.example/app", "key-twitch", H);
  add_through_editor(rig, "YouTube", "rtmp://a.youtube.example/live2", "key-youtube", H);
  add_through_editor(rig, "TikTok", "rtmps://push.tiktok.example/stage", "key-tiktok", V);
  REQUIRE_EQ(rig.ctl.snapshot().destinations.size(), 3u);
  const auto twitch = rig.ctl.snapshot().destinations[0].id;
  const auto youtube = rig.ctl.snapshot().destinations[1].id;
  const auto tiktok = rig.ctl.snapshot().destinations[2].id;
  CHECK(rig.destination(tiktok).canvas == V);

  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  REQUIRE_EQ(rig.fakes.streaming.starts.size(), 3u);
  CHECK_EQ(rig.fakes.streaming.starts[1].key, "key-youtube");
  CHECK(rig.fakes.streaming.starts[2].canvas == V);
  rig.fakes.streaming.live(rig.destination(twitch).session);
  rig.fakes.streaming.live(rig.destination(youtube).session);
  rig.fakes.streaming.fail(rig.destination(tiktok).session,
                           {ErrorKind::OutputFailed, "Rejected key-tiktok"});
  rig.pump();
  rig.core.stream_events().reconnecting(rig.destination(youtube).session,
                                        {ErrorKind::OutputFailed, "Connection lost"});
  rig.pump();
  CHECK(shows(rig, "Live"));
  CHECK(shows(rig, "Reconnecting"));
  CHECK(shows(rig, "Connection lost"));
  CHECK(shows(rig, "Failed"));
  CHECK(shows(rig, "Rejected ***"));
  CHECK(shows(rig, "1 of 3 live"));
  for (const char* key : {"key-twitch", "key-youtube", "key-tiktok"}) CHECK(!shows(rig, key));

  // Scenes still switch while recording and broadcasting.
  rig.click(control(Action::SelectScene, soon));
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().scene.active, soon);
  CHECK(rig.destination(twitch).phase == StreamPhase::Live);

  // Retry the failed one; the others are left alone.
  rig.click(control(Action::RetryDestination, tiktok));
  rig.pump();
  rig.fakes.streaming.live(rig.destination(tiktok).session);
  rig.pump();
  CHECK(rig.destination(tiktok).phase == StreamPhase::Live);
  CHECK(rig.fakes.streaming.stops.empty());

  // Turn one off: only its session stops. Then edit it without retyping the key.
  CHECK(!rig.has_hit(control(Action::EditDestination, twitch)));  // busy
  const auto twitch_session = rig.destination(twitch).session;
  rig.click(control(Action::ToggleDestination, twitch));
  rig.pump();
  REQUIRE_EQ(rig.fakes.streaming.stops.size(), 1u);
  CHECK(rig.fakes.streaming.stops[0] == twitch_session);
  rig.fakes.streaming.stopped(twitch_session);
  rig.pump();
  CHECK(rig.destination(twitch).phase == StreamPhase::Idle);
  rig.click(control(Action::EditDestination, twitch));
  rig.ctl.key_press({Key::Backspace, false, true, false});
  rig.type("Twitch main");
  rig.key(Key::Enter);
  rig.pump();
  CHECK_EQ(rig.destination(twitch).name, "Twitch main");
  CHECK(rig.destination(twitch).destination.key_set);
  rig.click(control(Action::ToggleDestination, twitch));
  rig.pump();
  REQUIRE_EQ(rig.fakes.streaming.starts.size(), 5u);
  CHECK_EQ(rig.fakes.streaming.starts.back().key, "key-twitch");  // kept

  // Stop everything of the broadcast; the recording goes on.
  rig.fakes.streaming.auto_stop = true;
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  CHECK(!rig.ctl.snapshot().broadcasting);
  for (const auto& d : rig.ctl.snapshot().destinations) CHECK(!d.busy());
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);

  rig.click(control(Action::EditDestination, youtube));
  rig.click(control(Action::DeleteDestination));
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().destinations.size(), 2u);
  CHECK(rig.ctl.snapshot() == rig.core.snapshot());
}

OBSUNIX_TEST(fixing_a_failed_destination_during_a_broadcast_reconnects_it) {
  StudioRig rig;
  rig.share_screen();
  const auto good = rig.add_destination("Good");
  const auto bad = rig.add_destination("Bad", CanvasId::Horizontal, "wrong-key");
  rig.core.submit(StartBroadcast{});
  rig.pump();
  rig.fakes.streaming.live(rig.destination(good).session);
  rig.fakes.streaming.fail(rig.destination(bad).session, {ErrorKind::OutputFailed, "Rejected"});
  rig.pump();

  rig.click(control(Action::EditDestination, bad));
  CHECK(shows(rig, "connects as soon as you save"));
  rig.click(control(Action::FieldKey));
  rig.type("right-key");
  rig.key(Key::Enter);
  rig.pump();
  REQUIRE_EQ(rig.fakes.streaming.starts.size(), 3u);
  CHECK_EQ(rig.fakes.streaming.starts.back().key, "right-key");
  CHECK(rig.destination(bad).phase == StreamPhase::Connecting);
  CHECK(rig.destination(good).phase == StreamPhase::Live);
  CHECK(rig.fakes.streaming.stops.empty());
}

OBSUNIX_TEST(scene_prompts_offer_names_and_can_be_cancelled) {
  StudioRig rig;
  rig.click(control(Action::NewScene));
  CHECK_EQ(rig.ctl.view().prompt->field->placeholder, "Scene 2");
  rig.key(Key::Escape);
  CHECK(!rig.ctl.view().prompt.has_value());
  CHECK(rig.ctl.focus() == control(Action::NewScene));
  CHECK(rig.sent.empty());

  rig.key(Key::Enter);  // the button has focus again
  rig.key(Key::Enter);  // accept the offered name
  rig.pump();
  REQUIRE_EQ(rig.ctl.snapshot().scene.scenes.size(), 2u);
  CHECK_EQ(rig.scene().name, "Scene 2");

  rig.click(control(Action::DuplicateScene));
  rig.click(control(Action::ConfirmPrompt));
  rig.pump();
  CHECK_EQ(rig.scene().name, "Scene 2 copy");
}

OBSUNIX_TEST(removing_a_scene_asks_first) {
  StudioRig rig;
  CHECK(!rig.has_hit(control(Action::RemoveScene)));  // the last one stays
  rig.core.submit(CreateScene{"Second"});
  rig.pump();
  const auto first = rig.ctl.snapshot().scene.scenes[0].id;

  rig.focus_on(control(Action::SelectScene, first));
  rig.key(Key::Delete);
  REQUIRE(rig.ctl.view().prompt.has_value());
  CHECK(rig.ctl.focus() == control(Action::CancelPrompt));  // the safe choice
  rig.key(Key::Enter);
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().scene.scenes.size(), 2u);

  rig.click(control(Action::RemoveScene));
  rig.click(control(Action::ConfirmPrompt));
  rig.pump();
  REQUIRE_EQ(rig.ctl.snapshot().scene.scenes.size(), 1u);
  CHECK_EQ(rig.ctl.snapshot().scene.scenes[0].id, first);
}

OBSUNIX_TEST(closing_during_a_broadcast_stops_it_and_keeps_an_open_editor) {
  StudioRig rig;
  rig.share_screen();
  rig.add_destination("Main");
  rig.core.submit(StartBroadcast{});
  rig.pump();

  rig.click(control(Action::AddDestination));
  rig.type("Half typed");
  CHECK(!rig.ctl.request_close());
  rig.redraw();
  REQUIRE(rig.ctl.view().dialog.has_value());
  CHECK(!rig.ctl.wants_text_input());
  rig.key(Key::Escape);  // keep the studio open
  REQUIRE(rig.ctl.view().editor.has_value());
  CHECK_EQ(rig.ctl.view().editor->name.text, "Half typed");

  CHECK(!rig.ctl.request_close());
  rig.redraw();
  rig.click(control(Action::StopOutputsAndClose));
  rig.pump();
  CHECK_EQ(rig.sent.back(), "StopBroadcast");
  CHECK(!rig.ctl.close_ready());
  rig.fakes.streaming.stopped(rig.fakes.streaming.last_session());
  rig.pump();
  CHECK(rig.ctl.close_ready());
}

OBSUNIX_TEST(an_idle_studio_asks_for_no_redraws) {
  StudioRig rig;
  rig.add_destination("Main");
  rig.ctl.tick();
  rig.ctl.take_dirty();
  for (int i = 0; i < 3; ++i) {
    rig.fakes.clock.advance(std::chrono::seconds(1));
    rig.pump();
    CHECK(!rig.ctl.tick());
    CHECK(!rig.ctl.take_dirty());
  }
}
