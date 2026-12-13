// Presentation rules: what the studio shows for each core state.

#include "model.hpp"
#include "obsunix/obsunix.hpp"
#include "text.hpp"
#include "ui_fixture.hpp"

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::testing;

namespace {

SourceDescriptor descriptor(SourceSlot slot, std::string label, ShareKind kind = ShareKind::Unknown) {
  SourceDescriptor d;
  d.slot = slot;
  d.device_id = "dev:" + label;
  d.label = std::move(label);
  d.share_kind = kind;
  return d;
}

Snapshot active_screen(ShareKind kind, std::string label = "HDMI-A-1") {
  Snapshot s;
  auto& src = s.source(SourceSlot::Screen);
  src.status = SourceStatus::Active;
  src.session = SessionId{1};
  src.descriptor = descriptor(SourceSlot::Screen, std::move(label), kind);
  return s;
}

}  // namespace

OBSUNIX_TEST(idle_studio_points_the_user_at_sources) {
  const auto v = build_view(Snapshot{}, LocalUi{});
  CHECK(!v.canvases[0].has_video);
  CHECK_EQ(v.canvases[0].empty_title, "Nothing to show yet");
  CHECK_EQ(v.screen.status.text, "Not selected");
  CHECK_EQ(v.camera.status.text, "Not selected");
  CHECK_EQ(v.mic.device.status.text, "Not selected");
  CHECK(!v.screen.remove.enabled);
  CHECK_EQ(v.session.text, "Idle");
  CHECK_EQ(v.recording.status.text, "Ready");
  CHECK_EQ(v.broadcast.status.text, "Not live");
  CHECK_EQ(v.recording.action.label, "Start recording");
  CHECK_EQ(v.broadcast.action.label, "Start broadcast");
  CHECK(!v.broadcast.action.enabled);  // no destination yet
  CHECK(!v.broadcast.hint.empty());
  CHECK(!v.recording.hint.empty());  // no video source yet
}

OBSUNIX_TEST(display_and_window_shares_are_told_apart) {
  CHECK_EQ(build_view(active_screen(ShareKind::Display), {}).screen.status.text,
           "Sharing a display");
  CHECK_EQ(build_view(active_screen(ShareKind::Window, "Terminal"), {}).screen.status.text,
           "Sharing a window");
  const auto v = build_view(active_screen(ShareKind::Window, "Terminal"), {});
  CHECK_EQ(v.screen.name, "Terminal");
  CHECK(v.canvases[0].has_video);
  CHECK_EQ(v.session.text, "Previewing");
}

OBSUNIX_TEST(lost_window_keeps_the_camera_visible_and_says_sharing_ended) {
  auto s = active_screen(ShareKind::Window, "Terminal");
  s.source(SourceSlot::Screen).status = SourceStatus::Unavailable;
  s.source(SourceSlot::Screen).session = {};
  s.source(SourceSlot::Screen).reason = Reason{ErrorKind::InputLost, "The shared window was closed"};
  auto& cam = s.source(SourceSlot::Camera);
  cam.status = SourceStatus::Active;
  cam.descriptor = descriptor(SourceSlot::Camera, "Webcam");
  s.scene.layout = Layout::ScreenWithCameraOverlay;

  const auto v = build_view(s, {});
  CHECK_EQ(v.screen.status.text, "Sharing ended");
  CHECK_EQ(v.screen.detail, "The shared window was closed");
  CHECK(v.canvases[0].has_video);
  CHECK_EQ(v.canvases[0].caption, "Viewers see the camera (screen unavailable)");
  CHECK_EQ(v.screen.choose.label, "Share screen or window\xE2\x80\xA6");  // offers to select again
}

OBSUNIX_TEST(single_source_layouts_show_only_their_source) {
  auto s = active_screen(ShareKind::Display);
  s.scene.layout = Layout::CameraOnly;
  const auto v = build_view(s, {});
  CHECK(!v.canvases[0].has_video);
  CHECK_EQ(v.canvases[0].empty_title, "No camera in the scene");
}

OBSUNIX_TEST(denial_and_cancellation_are_distinguished) {
  Snapshot s;
  auto& screen = s.source(SourceSlot::Screen);
  screen.status = SourceStatus::Failed;
  screen.reason = Reason{ErrorKind::PermissionDenied, "Screen access was denied"};
  CHECK_EQ(build_view(s, {}).screen.status.text, "Permission denied");
  screen.reason = Reason{ErrorKind::Cancelled, "Selection cancelled"};
  CHECK_EQ(build_view(s, {}).screen.status.text, "Selection cancelled");
}

OBSUNIX_TEST(pending_replacement_keeps_the_current_source_on_screen) {
  auto s = active_screen(ShareKind::Window, "Terminal");
  s.source(SourceSlot::Screen).pending_session = SessionId{2};
  const auto v = build_view(s, {});
  CHECK_EQ(v.screen.name, "Terminal");
  CHECK_EQ(v.screen.status.text, "Sharing a window");
  CHECK(v.screen.detail.find("replacement") != std::string::npos);
}

OBSUNIX_TEST(recording_states_render_distinctly) {
  Snapshot s = active_screen(ShareKind::Display);
  s.recording.location = "/videos";
  LocalUi ui;
  ui.now = std::chrono::seconds(100);

  s.recording.phase = RecordingPhase::Starting;
  s.recording.since = std::chrono::seconds(99);
  auto v = build_view(s, ui);
  CHECK_EQ(v.recording.status.text, "Starting\xE2\x80\xA6");
  CHECK(v.recording.action.pending);
  CHECK(v.recording.action.enabled);  // can still be stopped

  s.recording.phase = RecordingPhase::Recording;
  s.recording.since = std::chrono::seconds(35);
  v = build_view(s, ui);
  CHECK_EQ(v.recording.status.text, "Recording");
  CHECK_EQ(v.recording.elapsed, "01:05");
  CHECK_EQ(v.recording.action.label, "Stop recording");
  CHECK_EQ(v.session.text, "Recording");

  s.recording.phase = RecordingPhase::Finalizing;
  v = build_view(s, ui);
  CHECK(!v.recording.action.enabled);
  CHECK(v.recording.detail.find("not saved until") != std::string::npos);

  s.recording.phase = RecordingPhase::Saved;
  s.recording.saved_path = "/videos/recording-1.mkv";
  v = build_view(s, ui);
  CHECK_EQ(v.recording.status.text, "Saved");
  CHECK_EQ(v.recording.detail, "Saved to /videos/recording-1.mkv");
}

OBSUNIX_TEST(failed_recording_marks_a_partial_file_as_incomplete) {
  Snapshot s;
  s.recording.phase = RecordingPhase::Failed;
  s.recording.reason = Reason{ErrorKind::OutputFailed, "The disk is full"};
  auto v = build_view(s, {});
  CHECK_EQ(v.recording.status.text, "Failed");
  CHECK(v.recording.detail.find("partial") == std::string::npos);
  CHECK_EQ(v.recording.action.label, "Try again");

  s.recording.partial_path = "/videos/part.mkv";
  v = build_view(s, {});
  CHECK(v.recording.detail.find("partial file") != std::string::npos);
  CHECK(v.recording.detail.find("not a complete recording") != std::string::npos);
  CHECK(v.session.text.find("Needs attention") != std::string::npos);
}

namespace {

DestinationState destination(std::uint64_t id, std::string name, StreamPhase phase,
                             CanvasId canvas = CanvasId::Horizontal) {
  DestinationState d;
  d.id = DestinationId{id};
  d.name = std::move(name);
  d.phase = phase;
  d.canvas = canvas;
  d.destination = {"rtmps://live.example.com/app", true, "********"};
  return d;
}

}  // namespace

OBSUNIX_TEST(destination_states_and_independent_status) {
  Snapshot s = active_screen(ShareKind::Display);
  LocalUi ui;
  ui.now = std::chrono::seconds(12);
  s.broadcasting = true;
  s.destinations = {destination(1, "A", StreamPhase::Connecting)};
  auto v = build_view(s, ui);
  CHECK_EQ(v.broadcast.rows[0].status.text, "Connecting\xE2\x80\xA6");
  CHECK_EQ(v.broadcast.action.label, "Stop broadcast");  // stoppable while connecting
  CHECK(v.broadcast.action.enabled);
  CHECK(!v.broadcast.rows[0].edit.enabled);  // busy destinations are not edited

  s.destinations[0].phase = StreamPhase::Live;
  s.destinations[0].since = std::chrono::seconds(2);
  s.destinations.push_back(destination(2, "B", StreamPhase::Reconnecting, CanvasId::Vertical));
  s.destinations[1].reason = Reason{ErrorKind::OutputFailed, "The connection dropped"};
  s.recording.phase = RecordingPhase::Recording;
  v = build_view(s, ui);
  CHECK_EQ(v.broadcast.rows[0].elapsed, "00:10");
  CHECK_EQ(v.broadcast.rows[1].status.text, "Reconnecting\xE2\x80\xA6");
  CHECK_EQ(v.broadcast.rows[1].detail, "The connection dropped");
  CHECK(v.broadcast.rows[1].target.starts_with("9:16"));
  CHECK_EQ(v.broadcast.status.text, "1 of 2 live");
  CHECK_EQ(v.session.text, "Live and recording  \xE2\x80\xA2  Reconnecting");
  CHECK_EQ(v.canvases[0].uses.size(), 2u);  // recorded and live
  CHECK(v.canvases[1].uses.empty());        // vertical is reconnecting, not live

  // A failure is shown beside its destination while the recording indicator stays.
  s.destinations[1].phase = StreamPhase::Failed;
  s.destinations[1].reason = Reason{ErrorKind::OutputFailed, "Rejected"};
  v = build_view(s, ui);
  CHECK_EQ(v.broadcast.rows[1].detail, "Rejected");
  CHECK(v.broadcast.rows[1].retry.has_value());
  CHECK(v.broadcast.rows[1].edit.enabled);
  CHECK_EQ(v.recording.status.text, "Recording");
  CHECK_EQ(v.recording.action.label, "Stop recording");
}

OBSUNIX_TEST(stream_keys_are_never_part_of_the_view) {
  Snapshot s;
  s.destinations = {destination(1, "A", StreamPhase::Idle)};
  LocalUi ui;
  ui.editor.emplace();
  ui.editor->id = DestinationId{1};
  auto v = build_view(s, ui);
  CHECK_EQ(v.editor->key.text, "");  // a stored key is only mentioned
  CHECK(v.editor->key.placeholder.starts_with("Key stored"));

  ui.editor->key.text = "sk_live_abc123";
  ui.editor->key.cursor = ui.editor->key.text.size();
  v = build_view(s, ui);
  CHECK(v.editor->key.text.find("sk_live") == std::string::npos);
  CHECK_EQ(utf8_length(v.editor->key.text), utf8_length(ui.editor->key.text));
  CHECK_EQ(v.editor->key.cursor, v.editor->key.text.size());
}

OBSUNIX_TEST(listed_servers_drop_everything_that_could_hold_a_key) {
  CHECK_EQ(public_endpoint("rtmps://live.example.com/app"), "live.example.com");
  CHECK_EQ(public_endpoint("rtmp://host:1935/app/sk_live_1?token=2"), "host:1935");
  CHECK_EQ(public_endpoint("rtmp://user:secret@host/app"), "host");
  CHECK_EQ(public_endpoint("sk_live_pasted_by_mistake"), "not an rtmp:// URL");
  CHECK_EQ(public_endpoint(""), "no server");
}

OBSUNIX_TEST(a_preset_is_selected_only_while_the_layers_match_it) {
  Snapshot s;
  Scene scene;
  scene.id = SceneId{1};
  scene.name = "One";
  apply_preset(scene, Layout::ScreenWithCameraOverlay);
  s.scene.scenes = {scene};
  s.scene.active = scene.id;
  s.scene.layout = scene.layout;
  CHECK(build_view(s, {}).layouts[2].selected);

  s.scene.scenes[0].canvas(CanvasId::Vertical).layer(SourceSlot::Camera).rect.x = 0.1f;
  const auto v = build_view(s, {});
  for (const auto& option : v.layouts) CHECK(!option.selected);
}

OBSUNIX_TEST(mic_gain_shows_the_drag_value_until_confirmed) {
  Snapshot s;
  s.scene.mic.gain = 1.0f;
  LocalUi ui;
  auto v = build_view(s, ui);
  CHECK_EQ(v.mic.gain_text, "100%");
  CHECK(!v.mic.gain_pending);
  ui.gain_drag = 1.5f;
  v = build_view(s, ui);
  CHECK_EQ(v.mic.gain_text, "150%");
  CHECK(v.mic.gain_pending);
}

OBSUNIX_TEST(elapsed_time_formats) {
  CHECK_EQ(format_elapsed(std::chrono::seconds(0)), "00:00");
  CHECK_EQ(format_elapsed(std::chrono::seconds(65)), "01:05");
  CHECK_EQ(format_elapsed(std::chrono::seconds(3725)), "1:02:05");
  CHECK_EQ(format_elapsed(std::chrono::seconds(-3)), "00:00");
}

OBSUNIX_TEST(text_helpers_respect_code_points) {
  const WidthFn w = [](std::string_view s) { return static_cast<float>(utf8_length(s)) * 10; };
  CHECK_EQ(ellipsize(w, "hello", 100), "hello");
  CHECK_EQ(ellipsize(w, "hello world", 60), "hello\xE2\x80\xA6");
  CHECK_EQ(ellipsize(w, "h\xC3\xA9llo w\xC3\xB3rld", 60), "h\xC3\xA9llo\xE2\x80\xA6");
  CHECK_EQ(ellipsize(w, "abc", 5), "");

  const auto lines = wrap(w, "one two three four", 80, 4);
  CHECK_EQ(lines.size(), 3u);
  CHECK_EQ(lines[0], "one two");
  CHECK_EQ(lines[1], "three");
  const auto cut = wrap(w, "one two three four five six", 80, 2);
  CHECK_EQ(cut.size(), 2u);
  CHECK(cut[1].size() >= 3 && cut[1].substr(cut[1].size() - 3) == "\xE2\x80\xA6");
  const auto split = wrap(w, "abcdefghijkl", 50, 5);
  CHECK_EQ(split.size(), 3u);
  CHECK_EQ(split[0], "abcde");

  std::size_t i = 0;
  const std::string s = "a\xC3\xA9\xE2\x82\xAC";
  CHECK_EQ(utf8_decode(s, i), char32_t{'a'});
  CHECK_EQ(utf8_decode(s, i), char32_t{0xE9});
  CHECK_EQ(utf8_decode(s, i), char32_t{0x20AC});
  CHECK_EQ(utf8_prev(s, s.size()), 3u);
}

OBSUNIX_TEST(service_icons_follow_the_ingest_host_independently_of_display_names) {
  Snapshot snap = active_screen(ShareKind::Display);
  snap.destinations.push_back(destination(1, "YouTube", StreamPhase::Idle));
  const auto icon = [&](const char* url) {
    snap.destinations.front().destination.endpoint = url;
    return build_view(snap, {}).broadcast.rows.front().service;
  };
  CHECK(icon(kStreamServices[1].endpoint) == ServiceIcon::YouTube);
  CHECK(icon(kStreamServices[2].endpoint) == ServiceIcon::Twitch);
  CHECK(icon(kStreamServices[3].endpoint) == ServiceIcon::Facebook);
  CHECK(icon("rtmps://test.TikTok.com:443/live") == ServiceIcon::TikTok);
  CHECK(icon("rtmps://test.kick.com/app") == ServiceIcon::Kick);
  CHECK(icon("rtmps://test.instagram.com/app") == ServiceIcon::Instagram);
  CHECK(icon("rtmps://notyoutube.com/app") == ServiceIcon::Custom);
  CHECK(icon("rtmps://youtube.com.example/app") == ServiceIcon::Custom);
  CHECK(icon("rtmps://example.test/youtube.com") == ServiceIcon::Custom);
}
