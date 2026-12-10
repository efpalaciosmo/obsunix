// Recording and streaming lifecycles, validation, redaction, and independence.

#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::testing;

namespace {

constexpr const char* kKey = "live_secret_key_123";

struct Rig {
  FakeBackends fakes;
  Core core{fakes.adapters(), fakes.clock};
  HeadlessClient client{core};

  const RecordingState& rec() const { return client.state().recording; }
  const DestinationState& stream() const { return client.state().destinations.at(0); }

  Rig() {
    fakes.screen.mode = FakeCapture::Mode::Succeed;
    client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
    client.issue(SetRecordingLocation{"/videos"});
    client.issue(AddDestination{"main", "rtmps://live.example/app", kKey});
  }

  void start_recording_and_confirm() {
    client.issue(StartRecording{});
    fakes.recording.started(fakes.recording.last_session());
    client.pump();
  }
  void go_live() {
    client.issue(StartBroadcast{});
    fakes.streaming.live(fakes.streaming.last_session());
    client.pump();
  }
};

}  // namespace

// ------------------------------------------------------------- recording ----

OBSUNIX_TEST(recording_lifecycle_reaches_saved_only_after_finalization) {
  Rig rig;
  rig.fakes.clock.set(std::chrono::seconds(10));
  rig.client.issue(StartRecording{});
  CHECK_EQ(rig.rec().phase, RecordingPhase::Starting);
  CHECK_EQ(rig.rec().since, std::chrono::nanoseconds(std::chrono::seconds(10)));
  REQUIRE_EQ(rig.fakes.recording.starts.size(), 1u);
  CHECK_EQ(rig.fakes.recording.starts[0].location, std::filesystem::path("/videos"));
  const auto session = rig.fakes.recording.last_session();
  CHECK_EQ(rig.rec().session, session);

  rig.fakes.recording.started(session);
  rig.client.pump();
  CHECK_EQ(rig.rec().phase, RecordingPhase::Recording);

  rig.client.issue(StopRecording{});
  CHECK_EQ(rig.rec().phase, RecordingPhase::Finalizing);  // not saved yet
  CHECK(!rig.rec().saved_path.has_value());
  CHECK_EQ(rig.fakes.recording.stops.size(), 1u);

  rig.fakes.recording.saved(session, "/videos/clip.mkv");
  rig.client.pump();
  CHECK_EQ(rig.rec().phase, RecordingPhase::Saved);
  CHECK_EQ(rig.rec().saved_path, std::optional<std::filesystem::path>{"/videos/clip.mkv"});
  CHECK(rig.client.mirrors_core());
}

OBSUNIX_TEST(recording_can_be_repeated_with_a_new_session) {
  Rig rig;
  rig.fakes.recording.auto_start = true;
  rig.fakes.recording.auto_finalize = true;

  rig.client.issue(StartRecording{});
  const auto first = rig.fakes.recording.last_session();
  rig.client.issue(StopRecording{});
  REQUIRE_EQ(rig.rec().phase, RecordingPhase::Saved);

  rig.client.issue(StartRecording{});
  const auto second = rig.fakes.recording.last_session();
  CHECK(second != first);
  CHECK(!rig.rec().saved_path.has_value());  // cleared for the new session
  rig.client.issue(StopRecording{});
  CHECK_EQ(rig.rec().phase, RecordingPhase::Saved);
  CHECK(rig.fakes.recording.path_for(first) != rig.fakes.recording.path_for(second));
}

OBSUNIX_TEST(recording_start_requires_location_and_video) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  auto id = client.issue(StartRecording{});
  CHECK(client.rejection(id).has_value());  // no video, no location

  fakes.screen.mode = FakeCapture::Mode::Succeed;
  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  id = client.issue(StartRecording{});
  REQUIRE(client.rejection(id).has_value());  // no location yet
  CHECK_EQ(client.rejection(id)->message, "Choose a save location first");

  client.issue(SetRecordingLocation{"/videos"});
  client.issue(SetLayout{Layout::CameraOnly});  // layout shows no available video
  id = client.issue(StartRecording{});
  CHECK(client.rejection(id).has_value());
  CHECK(fakes.recording.starts.empty());
}

OBSUNIX_TEST(recording_failure_keeps_the_partial_file_distinct_from_saved) {
  Rig rig;
  rig.start_recording_and_confirm();
  rig.fakes.recording.fail(rig.fakes.recording.last_session(),
                           {ErrorKind::OutputFailed, "No space left on device"},
                           std::filesystem::path("/videos/clip.mkv.part"));
  rig.client.pump();

  CHECK_EQ(rig.rec().phase, RecordingPhase::Failed);
  CHECK(!rig.rec().saved_path.has_value());
  CHECK_EQ(rig.rec().partial_path, std::optional<std::filesystem::path>{"/videos/clip.mkv.part"});
  CHECK_EQ(rig.rec().reason->kind, ErrorKind::OutputFailed);

  // The user picks another folder and records again.
  rig.client.issue(SetRecordingLocation{"/elsewhere"});
  rig.client.issue(StartRecording{});
  CHECK_EQ(rig.rec().phase, RecordingPhase::Starting);
  CHECK(!rig.rec().partial_path.has_value());
  CHECK(!rig.rec().reason.has_value());
}

OBSUNIX_TEST(unwritable_location_fails_while_starting) {
  Rig rig;
  rig.client.issue(StartRecording{});
  rig.fakes.recording.fail(rig.fakes.recording.last_session(),
                           {ErrorKind::OutputFailed, "The folder is not writable"});
  rig.client.pump();
  CHECK_EQ(rig.rec().phase, RecordingPhase::Failed);
  CHECK(!rig.rec().partial_path.has_value());
}

OBSUNIX_TEST(recording_ignores_events_from_other_sessions_and_phases) {
  Rig rig;
  rig.start_recording_and_confirm();
  const auto session = rig.fakes.recording.last_session();

  rig.client.clear_updates();
  rig.fakes.recording.saved(session, "/videos/early.mkv");   // not finalizing
  rig.fakes.recording.started(SessionId{999});                // unknown session
  rig.fakes.recording.fail(SessionId{999}, {ErrorKind::OutputFailed, "x"});
  rig.client.pump();
  CHECK(rig.client.updates().empty());
  CHECK_EQ(rig.rec().phase, RecordingPhase::Recording);
}

OBSUNIX_TEST(recording_location_and_double_start_are_rejected_while_active) {
  Rig rig;
  rig.start_recording_and_confirm();
  CHECK(rig.client.rejection(rig.client.issue(SetRecordingLocation{"/other"})).has_value());
  CHECK(rig.client.rejection(rig.client.issue(StartRecording{})).has_value());
  CHECK_EQ(rig.fakes.recording.starts.size(), 1u);
  rig.client.issue(StopRecording{});
  CHECK(rig.client.rejection(rig.client.issue(StopRecording{})).has_value());  // already finalizing
}

// ------------------------------------------------------------- streaming ----

OBSUNIX_TEST(streaming_lifecycle_connecting_live_stopping_idle) {
  Rig rig;
  rig.client.issue(StartBroadcast{});
  CHECK_EQ(rig.stream().phase, StreamPhase::Connecting);
  const auto session = rig.fakes.streaming.last_session();

  rig.fakes.streaming.live(session);
  rig.client.pump();
  CHECK_EQ(rig.stream().phase, StreamPhase::Live);

  rig.client.issue(StopBroadcast{});
  CHECK_EQ(rig.stream().phase, StreamPhase::Stopping);
  rig.fakes.streaming.stopped(session);
  rig.client.pump();
  CHECK_EQ(rig.stream().phase, StreamPhase::Idle);
  CHECK(rig.client.mirrors_core());
}

OBSUNIX_TEST(stream_key_reaches_the_adapter_but_never_observable_state) {
  Rig rig;
  rig.client.issue(StartBroadcast{});
  REQUIRE_EQ(rig.fakes.streaming.starts.size(), 1u);
  CHECK_EQ(rig.fakes.streaming.starts[0].key, kKey);
  CHECK_EQ(rig.fakes.streaming.starts[0].endpoint, "rtmps://live.example/app");

  CHECK(rig.stream().destination.key_set);
  CHECK_EQ(rig.stream().destination.masked_key, "********");

  std::string everything = to_text(rig.core.snapshot());
  for (const auto& line : rig.client.transcript()) everything += line;
  CHECK(everything.find(kKey) == std::string::npos);
}

OBSUNIX_TEST(stream_failure_message_is_redacted) {
  Rig rig;
  rig.client.issue(StartBroadcast{});
  rig.fakes.streaming.fail(rig.fakes.streaming.last_session(),
                           {ErrorKind::OutputFailed, std::string("Rejected publish to /app/") + kKey});
  rig.client.pump();

  CHECK_EQ(rig.stream().phase, StreamPhase::Failed);
  REQUIRE(rig.stream().reason.has_value());
  CHECK_EQ(rig.stream().reason->message, "Rejected publish to /app/***");
}

OBSUNIX_TEST(stream_validation_rejects_bad_destinations_before_contacting_the_backend) {
  FakeBackends fakes;
  fakes.screen.mode = FakeCapture::Mode::Succeed;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);
  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});

  CHECK(client.rejection(client.issue(StartBroadcast{})).has_value());  // nothing configured
  client.issue(AddDestination{"main", "http://live.example/app", "k"});
  const auto id = client.state().destinations.at(0).id;
  const auto configure = [&](const char* endpoint, const char* key) {
    client.issue(UpdateDestination{id, "main", endpoint, std::string(key)});
  };
  CHECK(client.rejection(client.issue(StartBroadcast{})).has_value());  // wrong scheme
  configure("rtmp://", "k");
  CHECK(client.rejection(client.issue(StartBroadcast{})).has_value());  // no host
  configure("rtmp://live.example/app", "");
  CHECK(client.rejection(client.issue(StartBroadcast{})).has_value());  // no key
  CHECK(fakes.streaming.starts.empty());

  configure("RTMP://live.example/app", "k");  // scheme is case-insensitive
  CHECK(!client.rejection(client.issue(StartBroadcast{})).has_value());
  CHECK_EQ(fakes.streaming.starts.size(), 1u);
}

OBSUNIX_TEST(stop_while_connecting_is_supported) {
  Rig rig;
  rig.client.issue(StartBroadcast{});
  const auto session = rig.fakes.streaming.last_session();
  rig.client.issue(StopBroadcast{});
  CHECK_EQ(rig.stream().phase, StreamPhase::Stopping);
  CHECK_EQ(rig.fakes.streaming.stops.size(), 1u);

  rig.fakes.streaming.live(session);  // raced with the stop: ignored
  rig.client.pump();
  CHECK_EQ(rig.stream().phase, StreamPhase::Stopping);

  rig.fakes.streaming.stopped(session);
  rig.client.pump();
  CHECK_EQ(rig.stream().phase, StreamPhase::Idle);
}

OBSUNIX_TEST(manual_retry_after_failure_uses_a_new_session) {
  Rig rig;
  rig.client.issue(StartBroadcast{});
  const auto first = rig.fakes.streaming.last_session();
  rig.fakes.streaming.fail(first, {ErrorKind::OutputFailed, "Connection refused"});
  rig.client.pump();
  REQUIRE_EQ(rig.stream().phase, StreamPhase::Failed);

  rig.client.issue(SetDestinationEnabled{rig.stream().id, false});
  rig.client.issue(SetDestinationEnabled{rig.stream().id, true});
  const auto second = rig.fakes.streaming.last_session();
  CHECK(second != first);
  CHECK_EQ(rig.stream().phase, StreamPhase::Connecting);
  CHECK(!rig.stream().reason.has_value());

  rig.fakes.streaming.fail(first, {ErrorKind::OutputFailed, "late echo"});  // stale
  rig.client.pump();
  CHECK_EQ(rig.stream().phase, StreamPhase::Connecting);
}

// ---------------------------------------------------------- independence ----

OBSUNIX_TEST(stream_failure_does_not_touch_the_recording) {
  Rig rig;
  rig.start_recording_and_confirm();
  rig.go_live();

  rig.fakes.streaming.fail(rig.fakes.streaming.last_session(),
                           {ErrorKind::OutputFailed, "Network dropped"});
  rig.client.pump();
  CHECK_EQ(rig.stream().phase, StreamPhase::Failed);
  CHECK_EQ(rig.rec().phase, RecordingPhase::Recording);
  CHECK(rig.fakes.recording.stops.empty());
}

OBSUNIX_TEST(recording_failure_does_not_touch_the_stream) {
  Rig rig;
  rig.start_recording_and_confirm();
  rig.go_live();

  rig.fakes.recording.fail(rig.fakes.recording.last_session(),
                           {ErrorKind::OutputFailed, "Disk full"});
  rig.client.pump();
  CHECK_EQ(rig.rec().phase, RecordingPhase::Failed);
  CHECK_EQ(rig.stream().phase, StreamPhase::Live);
  CHECK(rig.fakes.streaming.stops.empty());
}

OBSUNIX_TEST(each_stop_command_reaches_only_its_own_adapter) {
  Rig rig;
  rig.start_recording_and_confirm();
  rig.go_live();

  rig.client.issue(StopBroadcast{});
  CHECK_EQ(rig.fakes.streaming.stops.size(), 1u);
  CHECK(rig.fakes.recording.stops.empty());
  CHECK_EQ(rig.rec().phase, RecordingPhase::Recording);

  rig.client.issue(StopRecording{});
  CHECK_EQ(rig.fakes.recording.stops.size(), 1u);
  CHECK_EQ(rig.fakes.streaming.stops.size(), 1u);
}

OBSUNIX_TEST(outputs_idle_tracks_shutdown_progress) {
  Rig rig;
  CHECK(rig.core.snapshot().outputs_idle());
  rig.start_recording_and_confirm();
  CHECK(!rig.core.snapshot().outputs_idle());
  rig.client.issue(StopRecording{});
  CHECK(!rig.core.snapshot().outputs_idle());  // finalizing: the app must wait
  rig.fakes.recording.saved(rig.fakes.recording.last_session(), "/videos/a.mkv");
  rig.client.pump();
  CHECK(rig.core.snapshot().outputs_idle());
}
