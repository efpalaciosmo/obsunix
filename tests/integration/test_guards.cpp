// The encoder guards in front of the recording and streaming adapters, driven
// through the real Core. Independent of GStreamer: the encoder check is a stub.

#include "obsunix/core.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "output_guard.hpp"

using namespace obsunix;
using namespace obsunix::app;
using obsunix::testing::FakeBackends;
using obsunix::testing::FakeCapture;
using obsunix::testing::HeadlessClient;

namespace {

struct GuardRig {
  FakeBackends fakes;
  bool encoder_ok = true;
  Reason encoder_reason{ErrorKind::Unavailable, "no AAC encoder is installed"};
  GuardedRecording recording{fakes.recording, [this]() -> std::expected<std::string, Reason> {
                               if (encoder_ok) return "x264enc + fdkaacenc";
                               return std::unexpected(encoder_reason);
                             }};
  GuardedStreaming streaming{fakes.streaming, [this]() -> std::expected<std::string, Reason> {
                               if (encoder_ok) return "x264enc + fdkaacenc";
                               return std::unexpected(encoder_reason);
                             }};
  Core core{CoreAdapters{fakes.screen, fakes.camera, fakes.microphone, recording, streaming},
            fakes.clock};
  HeadlessClient client{core};

  GuardRig() {
    fakes.screen.mode = FakeCapture::Mode::Succeed;
    fakes.recording.auto_start = true;
    client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
    client.issue(SetRecordingLocation{"/tmp/obsunix-guard-test"});
    client.issue(AddDestination{"main", "rtmp://localhost/live", "super-secret-key"});
  }
  ~GuardRig() { core.shutdown(); }
};

}  // namespace

OBSUNIX_TEST(guard_start_fails_at_once_when_the_encoder_is_missing) {
  GuardRig rig;
  rig.encoder_ok = false;
  rig.client.issue(StartRecording{});
  const auto rec = rig.client.state().recording;
  CHECK_EQ(rec.phase, RecordingPhase::Failed);
  REQUIRE(rec.reason.has_value());
  CHECK_EQ(rec.reason->message, std::string("no AAC encoder is installed"));
  CHECK_EQ(rig.fakes.recording.starts.size(), 0u);  // the output never opened a file

  rig.client.issue(StartBroadcast{});
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Failed);
  CHECK_EQ(rig.fakes.streaming.starts.size(), 0u);
}

OBSUNIX_TEST(guard_passes_a_healthy_recording_through) {
  GuardRig rig;
  rig.client.issue(StartRecording{});
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Recording);
  rig.client.issue(StopRecording{});
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Finalizing);
  const auto session = rig.fakes.recording.last_session();
  rig.fakes.recording.saved(session, rig.fakes.recording.path_for(session));
  rig.client.pump();
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Saved);
}

OBSUNIX_TEST(guard_encoder_fault_fails_only_the_outputs_that_are_active) {
  GuardRig rig;
  rig.client.issue(StartRecording{});
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Recording);
  // The stream is idle: a fault must not turn it into a failure.
  const Reason fault{ErrorKind::OutputFailed, "the encoder stopped unexpectedly"};
  rig.recording.fault(fault);
  rig.streaming.fault(fault);
  rig.client.pump();

  const auto rec = rig.client.state().recording;
  CHECK_EQ(rec.phase, RecordingPhase::Failed);
  REQUIRE(rec.reason.has_value());
  CHECK_EQ(rec.reason->message, fault.message);
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Idle);
  // The recording adapter was told to stop so it can close its file.
  CHECK_EQ(rig.fakes.recording.stops.size(), 1u);
  CHECK_EQ(rig.fakes.recording.stops[0], rig.fakes.recording.last_session());

  // Whatever the adapter reports for that session afterwards is ignored.
  const auto session = rig.fakes.recording.last_session();
  rig.fakes.recording.saved(session, rig.fakes.recording.path_for(session));
  rig.client.pump();
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Failed);
  CHECK(rig.client.mirrors_core());
}

OBSUNIX_TEST(guard_fault_fails_recording_and_stream_independently_of_each_other) {
  GuardRig rig;
  rig.client.issue(StartRecording{});
  rig.client.issue(StartBroadcast{});
  rig.fakes.streaming.live(rig.fakes.streaming.last_session());
  rig.client.pump();
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Live);

  rig.recording.fault({ErrorKind::OutputFailed, "disk full"});  // only the recording fails
  rig.client.pump();
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Failed);
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Live);

  rig.streaming.fault({ErrorKind::OutputFailed, "the encoder stopped"});
  rig.client.pump();
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Failed);
  // The stream key never appears in the failure.
  CHECK(rig.client.state().destinations.at(0).reason->message.find("super-secret-key") == std::string::npos);
}

OBSUNIX_TEST(guard_encoder_fault_reaches_every_stream_destination) {
  GuardRig rig;
  rig.client.issue(AddDestination{"a", "rtmp://localhost/live", "key-a", CanvasId::Horizontal});
  rig.client.issue(AddDestination{"b", "rtmp://localhost/live", "key-b", CanvasId::Vertical});
  rig.client.issue(StartBroadcast{});
  REQUIRE_EQ(rig.fakes.streaming.starts.size(), 3u);  // the rig's own plus these two

  rig.streaming.fault({ErrorKind::OutputFailed, "the encoder stopped"});
  rig.client.pump();
  for (const auto& d : rig.client.state().destinations) CHECK_EQ(d.phase, StreamPhase::Failed);
  CHECK_EQ(rig.fakes.streaming.stops.size(), 3u);
}

OBSUNIX_TEST(guard_a_vertical_encoder_fault_leaves_the_horizontal_streams) {
  GuardRig rig;
  rig.client.issue(AddDestination{"tall", "rtmp://localhost/live", "key-b", CanvasId::Vertical});
  rig.client.issue(StartBroadcast{});
  rig.streaming.fault({ErrorKind::OutputFailed, "the encoder stopped"}, CanvasId::Vertical);
  rig.client.pump();
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Connecting);
  CHECK_EQ(rig.client.state().destinations.at(1).phase, StreamPhase::Failed);
  CHECK_EQ(rig.fakes.streaming.stops.size(), 1u);
}

OBSUNIX_TEST(guard_a_fault_with_nothing_active_does_nothing) {
  GuardRig rig;
  rig.recording.fault({ErrorKind::OutputFailed, "x"});
  rig.streaming.fault({ErrorKind::OutputFailed, "x"});
  rig.client.pump();
  CHECK_EQ(rig.client.state().recording.phase, RecordingPhase::Idle);
  CHECK_EQ(rig.client.state().destinations.at(0).phase, StreamPhase::Idle);
  CHECK_EQ(rig.fakes.recording.stops.size(), 0u);
}
