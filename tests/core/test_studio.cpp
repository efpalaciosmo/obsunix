// Scenes, streaming destinations and video settings.

#include <map>
#include <string>
#include <vector>

#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::testing;

namespace {

// Records every session; the test reports the outcomes.
class ManySessions final : public StreamingAdapter {
 public:
  void start(const StreamRequest& request, StreamEvents& events) override {
    started.push_back(request);
    sink = &events;
  }
  void stop(SessionId session) override { stopped.push_back(session); }
  std::vector<StreamRequest> started;
  std::vector<SessionId> stopped;
  StreamEvents* sink = nullptr;
};

struct Studio {
  FakeBackends fakes;
  ManySessions streaming;
  Core core{CoreAdapters{fakes.screen, fakes.camera, fakes.microphone, fakes.recording, streaming},
            fakes.clock};
  HeadlessClient client{core};

  Studio() {
    fakes.screen.mode = FakeCapture::Mode::Succeed;
    client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  }
  const Snapshot& state() { return client.state(); }
  const DestinationState& destination(std::size_t i) { return state().destinations.at(i); }
  void add(const std::string& name, CanvasId canvas = CanvasId::Horizontal) {
    client.issue(AddDestination{name, "rtmp://127.0.0.1/live", "key-" + name, canvas});
  }
};

}  // namespace

OBSUNIX_TEST(a_core_starts_with_one_selected_scene) {
  Studio studio;
  const auto& scene = studio.state().scene;
  REQUIRE_EQ(scene.scenes.size(), 1u);
  CHECK_EQ(scene.active, scene.scenes[0].id);
  for (auto canvas : kAllCanvases) {
    CHECK(scene.scenes[0].canvas(canvas).layer(SourceSlot::Screen).visible);
    CHECK(!scene.scenes[0].canvas(canvas).layer(SourceSlot::Camera).visible);
  }
}

OBSUNIX_TEST(scenes_are_created_duplicated_edited_and_removed) {
  Studio studio;
  const auto first = studio.state().scene.active;
  studio.client.issue(RenameScene{first, "Starting soon"});
  studio.client.issue(DuplicateScene{first, "On air"});
  const auto second = studio.state().scene.active;
  CHECK(second != first);

  // Moving the camera on the vertical canvas leaves the rest alone.
  const LayerRect rect{0.1f, 0.2f, 0.5f, 0.25f};
  studio.client.issue(SetLayer{second, CanvasId::Vertical, SourceSlot::Camera, rect, true});
  studio.client.issue(SetLayerOnTop{second, CanvasId::Vertical, SourceSlot::Screen, true});
  const Scene& edited = *studio.state().scene.find(second);
  CHECK_EQ(edited.canvas(CanvasId::Vertical).layer(SourceSlot::Camera).rect, rect);
  CHECK_EQ(edited.canvas(CanvasId::Vertical).layers[1].slot, SourceSlot::Screen);
  CHECK(!edited.canvas(CanvasId::Horizontal).layer(SourceSlot::Camera).visible);
  CHECK(!studio.state().scene.find(first)->canvas(CanvasId::Vertical).layer(SourceSlot::Camera).visible);

  studio.client.issue(SelectScene{first});
  CHECK_EQ(studio.state().scene.active, first);
  studio.client.issue(RemoveScene{first});
  CHECK_EQ(studio.state().scene.active, second);
  studio.client.issue(RemoveScene{second});  // the last one stays
  CHECK_EQ(studio.state().scene.scenes.size(), 1u);
  CHECK_EQ(studio.state(), studio.core.snapshot());
}

OBSUNIX_TEST(scene_history_restores_overlays_and_selection_without_rewinding_audio) {
  Studio studio;
  const auto& state = studio.state().scene;
  CHECK(!state.can_undo && !state.can_redo);
  studio.client.issue(CreateScene{"Closing"});
  const auto second = state.active;
  studio.client.issue(AddOverlay{second, OverlayKind::Text, "Credits"});
  const auto edited = state.scenes;
  studio.client.issue(RemoveScene{second});
  studio.client.issue(SetMicMuted{true});
  studio.client.issue(UndoSceneEdit{});
  CHECK_EQ(state.active, second);
  CHECK(state.scenes == edited);
  CHECK(state.can_redo && state.mic.muted);
  studio.client.issue(UndoSceneEdit{});
  CHECK(state.active_scene()->overlays.empty());
  studio.client.issue(RedoSceneEdit{});
  CHECK(state.scenes == edited);
  studio.client.issue(RenameScene{second, "Closing"});  // no-op
  studio.client.issue(RenameScene{second, ""});         // rejected
  CHECK(state.can_redo);
  studio.client.issue(SetLayout{Layout::CameraOnly});
  CHECK(!state.can_redo);
  studio.client.issue(UndoSceneEdit{});
  CHECK_EQ(state.layout, state.active_scene()->layout);
  CHECK(state.scenes == edited);
  CHECK_EQ(studio.state(), studio.core.snapshot());
}

OBSUNIX_TEST(invalid_layers_are_rejected) {
  Studio studio;
  const auto before = studio.state().scene;
  const auto id = before.active;
  studio.client.issue(SetLayer{id, CanvasId::Horizontal, SourceSlot::Microphone, {}, true});
  studio.client.issue(SetLayer{id, CanvasId::Horizontal, SourceSlot::SystemAudio, {}, true});
  studio.client.issue(SetLayer{id, CanvasId::Horizontal, SourceSlot::Screen, {2.0f, 0, 1, 1}, true});
  studio.client.issue(SetLayer{id, CanvasId::Horizontal, SourceSlot::Screen, {0, 0, 0, 1}, true});
  CHECK_EQ(studio.state().scene, before);
}

OBSUNIX_TEST(saved_scenes_are_restored_and_new_ids_do_not_collide) {
  Scene saved;
  saved.id = SceneId{7};
  saved.name = "Saved";
  apply_preset(saved, Layout::ScreenWithCameraOverlay);
  Scene broken = saved;
  broken.id = SceneId{9};
  broken.name.clear();

  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock, {saved, broken}, SceneId{9});
  HeadlessClient client(core);
  REQUIRE_EQ(client.state().scene.scenes.size(), 1u);
  CHECK_EQ(client.state().scene.scenes[0], saved);
  CHECK_EQ(client.state().scene.active, SceneId{7});
  CHECK_EQ(client.state().scene.layout, Layout::ScreenWithCameraOverlay);
  client.issue(CreateScene{"Next"});
  CHECK(client.state().scene.active.value > 7);
}

OBSUNIX_TEST(each_destination_has_its_own_session_and_state) {
  Studio studio;
  studio.add("a");
  studio.add("b");
  studio.add("c", CanvasId::Vertical);
  studio.client.issue(StartBroadcast{});
  REQUIRE_EQ(studio.streaming.started.size(), 3u);
  CHECK_EQ(studio.streaming.started[2].canvas, CanvasId::Vertical);
  CHECK_EQ(studio.streaming.started[1].destination, studio.destination(1).id);
  CHECK_EQ(studio.streaming.started[1].key, "key-b");
  for (const auto& request : studio.streaming.started) studio.streaming.sink->live(request.session);
  studio.core.pump();

  const auto session_b = studio.streaming.started[1].session;
  studio.streaming.sink->reconnecting(session_b,
                                      Reason{ErrorKind::OutputFailed, "lost key-b and key-a"});
  studio.core.pump();
  CHECK_EQ(studio.destination(0).phase, StreamPhase::Live);
  CHECK_EQ(studio.destination(1).phase, StreamPhase::Reconnecting);
  CHECK_EQ(studio.destination(2).phase, StreamPhase::Live);
  CHECK_EQ(studio.destination(1).reason->message, "lost *** and ***");
  CHECK(!studio.state().outputs_idle());

  studio.streaming.sink->live(session_b);
  studio.core.pump();
  CHECK_EQ(studio.destination(1).phase, StreamPhase::Live);
  CHECK(!studio.destination(1).reason);

  studio.client.issue(StopBroadcast{});
  CHECK_EQ(studio.streaming.stopped.size(), 3u);
  for (const auto& request : studio.streaming.started) studio.streaming.sink->stopped(request.session);
  studio.core.pump();
  CHECK(studio.state().outputs_idle());
  CHECK_EQ(studio.streaming.started.size(), 3u);  // nothing restarted
  CHECK_EQ(studio.state(), studio.core.snapshot());
}

OBSUNIX_TEST(toggling_a_destination_leaves_the_others_running) {
  Studio studio;
  studio.add("a");
  studio.add("b");
  studio.client.issue(StartBroadcast{});
  const auto a = studio.destination(0).id;
  const auto first_session = studio.destination(0).session;

  studio.client.issue(UpdateDestination{a, "a", "rtmp://127.0.0.1/x", std::nullopt,
                                        CanvasId::Horizontal});  // busy: rejected
  CHECK_EQ(studio.destination(0).destination.endpoint, "rtmp://127.0.0.1/live");

  studio.client.issue(SetDestinationEnabled{a, false});
  CHECK_EQ(studio.destination(0).phase, StreamPhase::Stopping);
  studio.client.issue(SetDestinationEnabled{a, true});  // restarts after the stop
  studio.streaming.sink->stopped(first_session);
  studio.core.pump();
  CHECK_EQ(studio.destination(0).phase, StreamPhase::Connecting);
  CHECK(studio.destination(0).session != first_session);
  CHECK_EQ(studio.streaming.stopped.size(), 1u);
  CHECK_EQ(studio.destination(1).phase, StreamPhase::Connecting);
}

OBSUNIX_TEST(a_destination_that_cannot_start_does_not_hold_back_the_rest) {
  Studio studio;
  studio.add("a");
  studio.client.issue(AddDestination{"bad", "http://nope", "key", CanvasId::Horizontal});
  studio.client.issue(StartBroadcast{});
  CHECK_EQ(studio.streaming.started.size(), 1u);
  CHECK_EQ(studio.destination(1).phase, StreamPhase::Failed);
  CHECK(studio.state().broadcasting);
}

OBSUNIX_TEST(video_settings_change_only_while_no_output_is_busy) {
  Studio studio;
  const VideoSettings fast{Resolution::P1080, 60, 0};
  CHECK_EQ(video_bitrate_kbps(studio.state().video), 3000u);  // 720p30, the default
  studio.client.issue(SetVideoSettings{fast});
  CHECK_EQ(studio.state().video, fast);
  CHECK_EQ(video_bitrate_kbps(studio.state().video), 6000u);

  studio.client.issue(SetVideoSettings{VideoSettings{Resolution::P720, 50, 0}});  // not offered
  studio.client.issue(SetVideoSettings{VideoSettings{Resolution::P720, 30, 100}});  // too low
  CHECK_EQ(studio.state().video, fast);

  studio.add("one");
  studio.client.issue(StartBroadcast{});
  studio.client.issue(SetVideoSettings{VideoSettings{}});
  CHECK_EQ(studio.state().video, fast);
  studio.client.issue(StopBroadcast{});
  studio.streaming.sink->stopped(studio.streaming.started.back().session);
  studio.core.pump();
  studio.client.issue(SetVideoSettings{VideoSettings{}});
  CHECK_EQ(studio.state().video, VideoSettings{});
  CHECK_EQ(studio.state(), studio.core.snapshot());
}

OBSUNIX_TEST(a_saved_key_is_restored_without_replacing_a_typed_one) {
  Studio studio;
  studio.client.issue(AddDestination{"saved", "rtmp://127.0.0.1/live", "", CanvasId::Horizontal});
  const auto id = studio.destination(0).id;
  CHECK(!studio.destination(0).destination.key_set);
  studio.client.issue(RestoreStreamKey{id, "from-the-store"});
  CHECK(studio.destination(0).destination.key_set);
  CHECK_EQ(studio.core.stream_key(id), "from-the-store");
  studio.client.issue(RestoreStreamKey{id, "too-late"});
  CHECK_EQ(studio.core.stream_key(id), "from-the-store");
  CHECK_EQ(studio.state(), studio.core.snapshot());
}

OBSUNIX_TEST(system_audio_is_its_own_source_with_its_own_volume) {
  FakeBackends fakes;
  fakes.system_audio.mode = FakeCapture::Mode::Succeed;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);
  client.issue(SelectSource{SourceSlot::SystemAudio, std::string("default")});
  client.issue(SetSystemGain{0.5f});
  client.issue(SetSystemMuted{true});
  client.issue(SetSystemGain{9.0f});  // out of range
  CHECK_EQ(client.state().source(SourceSlot::SystemAudio).status, SourceStatus::Active);
  CHECK_EQ(client.state().source(SourceSlot::Microphone).status, SourceStatus::Disabled);
  CHECK_EQ(client.state().scene.system_audio, (MicSettings{0.5f, true}));
  CHECK_EQ(client.state().scene.mic, MicSettings{});
}

OBSUNIX_TEST(a_host_without_system_audio_reports_it_unavailable) {
  FakeBackends fakes;
  Core core(CoreAdapters{fakes.screen, fakes.camera, fakes.microphone, fakes.recording,
                         fakes.streaming},
            fakes.clock);
  HeadlessClient client(core);
  client.issue(SelectSource{SourceSlot::SystemAudio, std::string("default")});
  CHECK_EQ(client.state().source(SourceSlot::SystemAudio).status, SourceStatus::Failed);
  CHECK_EQ(client.state().source(SourceSlot::SystemAudio).reason->kind, ErrorKind::Unavailable);
}

OBSUNIX_TEST(overlays_belong_to_their_scene_and_are_placed_per_canvas) {
  Studio studio;
  const auto first = studio.state().scene.active;
  studio.client.issue(AddOverlay{first, OverlayKind::Text, "Starting soon"});
  const auto overlay = studio.state().scene.find(first)->overlays.at(0).id;
  studio.client.issue(DuplicateScene{first, "On air"});
  const auto second = studio.state().scene.active;
  studio.client.issue(UpdateOverlay{second, overlay, "Live", TextColor::Orange, false});
  studio.client.issue(SetOverlayBox{second, CanvasId::Vertical, overlay, {0, 0, 0.5f, 0.1f}, false});
  studio.client.issue(SetLayout{Layout::CameraOnly});  // a preset keeps overlays

  const Overlay& changed = *studio.state().scene.find(second)->overlay(overlay);
  CHECK_EQ(changed.content, std::string("Live"));
  CHECK(!changed.box(CanvasId::Vertical).visible);
  CHECK_EQ(changed.box(CanvasId::Horizontal),
           default_overlay_box(OverlayKind::Text, CanvasId::Horizontal));
  CHECK_EQ(studio.state().scene.find(first)->overlay(overlay)->content,
           std::string("Starting soon"));

  const auto before = studio.state().scene;
  studio.client.issue(AddOverlay{second, OverlayKind::Text, "   "});
  studio.client.issue(AddOverlay{second, OverlayKind::Text, "two\nlines"});
  studio.client.issue(SetOverlayBox{second, CanvasId::Vertical, overlay, {2, 0, 1, 1}, true});
  studio.client.issue(RemoveOverlay{second, OverlayId{999}});
  CHECK_EQ(studio.state().scene, before);

  for (std::size_t i = 0; i < kMaxOverlays; ++i) {
    studio.client.issue(AddOverlay{second, OverlayKind::Text, "x"});
  }
  CHECK_EQ(studio.state().scene.find(second)->overlays.size(), kMaxOverlays);
  studio.client.issue(RemoveOverlay{second, overlay});
  CHECK(!studio.state().scene.find(second)->overlay(overlay));
  CHECK(studio.state().scene.find(first)->overlay(overlay) != nullptr);
}
