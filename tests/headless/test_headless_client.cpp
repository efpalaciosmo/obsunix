// P0 acceptance demonstration. A headless client (no compositor, no capture
// session, no toolkit) subscribes to core state, issues a command, and observes
// a deterministic transition, with every adapter replaced by a fake.

#include <vector>

#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::testing;

namespace {

// Selects a screen share (the fake grants it), mutes the mic, and starts and
// stops a recording. Returns the observed transcript.
std::vector<std::string> run_scenario() {
  FakeBackends fakes;
  fakes.screen.mode = FakeCapture::Mode::Succeed;
  fakes.recording.auto_start = true;
  fakes.recording.auto_finalize = true;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  client.issue(SetMicMuted{true});
  client.issue(SetRecordingLocation{"/videos"});
  fakes.clock.advance(std::chrono::seconds(1));
  client.issue(StartRecording{});
  fakes.clock.advance(std::chrono::seconds(5));
  client.issue(StopRecording{});

  REQUIRE(client.mirrors_core());
  return client.transcript();
}

}  // namespace

OBSUNIX_TEST(subscribe_receives_a_consistent_initial_snapshot) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  CHECK_EQ(client.initial().sequence, 0u);
  for (auto slot : kAllSlots) {
    CHECK_EQ(client.initial().source(slot).status, SourceStatus::Disabled);
    CHECK_EQ(client.initial().source(slot).slot, slot);
  }
  CHECK_EQ(client.initial().recording.phase, RecordingPhase::Idle);
  CHECK(client.initial().destinations.empty());
  CHECK(client.initial().outputs_idle());
  CHECK(client.updates().empty());
}

OBSUNIX_TEST(command_produces_a_deterministic_state_transition) {
  FakeBackends fakes;
  fakes.screen.mode = FakeCapture::Mode::Succeed;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  const auto id = client.issue(SelectSource{SourceSlot::Screen, std::nullopt});

  // The client sees the request become pending, then the grant arrive. The
  // first update is caused by the command; the second is an adapter event.
  REQUIRE_EQ(client.updates().size(), 2u);
  CHECK_EQ(client.updates()[0].cause, std::optional<CommandId>{id});
  CHECK(!client.updates()[1].cause.has_value());
  CHECK_EQ(client.transcript()[0], "#1 cmd=1 source screen status=opening session=0 pending=1");
  CHECK_EQ(client.transcript()[1],
           "#2 source screen status=active session=1 pending=0 device=\"portal:picked\"");

  const auto& screen = client.state().source(SourceSlot::Screen);
  CHECK_EQ(screen.status, SourceStatus::Active);
  CHECK_EQ(screen.session, SessionId{1});
  CHECK(client.mirrors_core());
}

OBSUNIX_TEST(identical_scripts_produce_identical_transcripts) {
  const auto first = run_scenario();
  const auto second = run_scenario();
  CHECK_EQ(first, second);

  const std::vector<std::string> expected = {
      "#1 cmd=1 source screen status=opening session=0 pending=1",
      "#2 source screen status=active session=1 pending=0 device=\"portal:picked\"",
      "#3 cmd=2 scene layout=screen-only mic.gain=1 mic.muted=yes system.gain=1 system.muted=no active=1"
      " scenes=1 [1 \"Scene 1\""
      " horizontal: screen+0,0,1x1 camera-0,0,1x1 vertical: screen+0,0,1x1 camera-0,0,1x1]",
      "#4 cmd=3 recording phase=idle session=0 location=\"/videos\"",
      "#5 cmd=4 recording phase=starting session=2 location=\"/videos\"",
      "#6 recording phase=recording session=2 location=\"/videos\"",
      "#7 cmd=5 recording phase=finalizing session=2 location=\"/videos\"",
      "#8 recording phase=saved session=2 location=\"/videos\" saved=\"/videos/recording-2.mkv\"",
  };
  CHECK_EQ(first, expected);
}

OBSUNIX_TEST(late_subscriber_sees_what_is_pending) {
  FakeBackends fakes;  // screen stays in Manual mode: the picker is "open"
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient first(core);
  first.issue(SelectSource{SourceSlot::Screen, std::nullopt});

  HeadlessClient late(core);
  const auto& screen = late.initial().source(SourceSlot::Screen);
  CHECK_EQ(screen.status, SourceStatus::Opening);
  CHECK_EQ(screen.pending_session, fakes.screen.last_session());
  CHECK_EQ(late.initial().sequence, first.state().sequence);

  fakes.screen.complete_open(fakes.screen.last_session(), {SourceSlot::Screen, "w1", "Terminal", ShareKind::Window, {}});
  late.pump();
  CHECK_EQ(late.state().source(SourceSlot::Screen).status, SourceStatus::Active);
  CHECK(late.mirrors_core());
  CHECK(first.mirrors_core());
  CHECK_EQ(late.updates().size(), 1u);  // only what happened after subscribing
}

OBSUNIX_TEST(rejected_command_is_reported_and_changes_nothing) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  const auto id = client.issue(StartRecording{});
  const auto reason = client.rejection(id);
  REQUIRE(reason.has_value());
  CHECK_EQ(reason->kind, ErrorKind::Rejected);
  CHECK_EQ(client.state().recording.phase, RecordingPhase::Idle);
  CHECK(fakes.recording.starts.empty());
  CHECK(client.mirrors_core());
}
