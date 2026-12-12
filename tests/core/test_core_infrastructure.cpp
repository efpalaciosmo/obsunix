// Delivery guarantees: ordering, subscription, threading, redaction helpers.

#include <atomic>
#include <thread>

#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::testing;

namespace {

struct CountingObserver final : StateObserver {
  int snapshots = 0;
  int updates = 0;
  std::function<void(const Update&)> on_each;
  void on_snapshot(const Snapshot&) override { ++snapshots; }
  void on_update(const Update& u) override {
    ++updates;
    if (on_each) on_each(u);
  }
};

}  // namespace

OBSUNIX_TEST(updates_are_contiguous_and_reproduce_the_snapshot) {
  FakeBackends fakes;
  fakes.screen.mode = FakeCapture::Mode::Succeed;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  client.issue(SetLayout{Layout::CameraOnly});
  client.issue(StartRecording{});  // rejected: still produces a sequenced update
  client.issue(SetMicMuted{true});

  std::uint64_t expected = client.initial().sequence;
  for (const auto& u : client.updates()) CHECK_EQ(u.sequence, ++expected);
  CHECK_EQ(core.snapshot().sequence, expected);
  CHECK_EQ(client.state(), core.snapshot());
}

OBSUNIX_TEST(commands_run_in_submission_order_and_get_increasing_ids) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  const auto a = core.submit(SetLayout{Layout::CameraOnly});
  const auto b = core.submit(SetLayout{Layout::ScreenOnly});
  const auto c = core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  CHECK(a < b); CHECK(b < c);
  CHECK(client.updates().empty());  // nothing happens until pump()

  CHECK_EQ(core.pump(), 3u);
  REQUIRE_EQ(client.updates().size(), 3u);
  CHECK_EQ(client.updates()[0].cause, std::optional<CommandId>{a});
  CHECK_EQ(client.updates()[2].cause, std::optional<CommandId>{c});
  CHECK_EQ(client.state().scene.layout, Layout::ScreenWithCameraOverlay);
  CHECK_EQ(core.pump(), 0u);
}

OBSUNIX_TEST(unsubscribed_observers_stop_receiving_updates) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  CountingObserver observer;
  const auto sub = core.subscribe(observer);
  CHECK_EQ(observer.snapshots, 1);

  core.submit(SetMicMuted{true});
  core.pump();
  CHECK_EQ(observer.updates, 1);

  core.unsubscribe(sub);
  core.submit(SetMicMuted{false});
  core.pump();
  CHECK_EQ(observer.updates, 1);
}

OBSUNIX_TEST(an_observer_may_unsubscribe_or_submit_from_inside_a_callback) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  CountingObserver quitter, bystander;
  SubscriptionId quitter_sub;
  quitter.on_each = [&](const Update&) { core.unsubscribe(quitter_sub); };
  quitter_sub = core.subscribe(quitter);
  core.subscribe(bystander);

  // A bystander that reacts to the first update by issuing another command.
  bool reacted = false;
  bystander.on_each = [&](const Update&) {
    if (!reacted) {
      reacted = true;
      core.submit(SetLayout{Layout::CameraOnly});
    }
  };

  core.submit(SetMicMuted{true});
  core.pump();

  CHECK_EQ(quitter.updates, 1);   // saw the first update, then left
  CHECK_EQ(bystander.updates, 2); // saw both: the follow-up ran in the same pump
  CHECK_EQ(core.snapshot().scene.layout, Layout::CameraOnly);
}

OBSUNIX_TEST(reentrant_pump_is_a_no_op) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  CountingObserver observer;
  std::size_t nested = 99;
  observer.on_each = [&](const Update&) { nested = core.pump(); };
  core.subscribe(observer);
  core.submit(SetMicMuted{true});
  core.pump();
  CHECK_EQ(nested, 0u);
}

OBSUNIX_TEST(wake_handler_fires_when_work_is_enqueued_from_any_thread) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);
  std::atomic<int> wakes{0};
  core.set_wake_handler([&] { ++wakes; });

  std::thread ui([&] { core.submit(SetLayout{Layout::CameraOnly}); });
  ui.join();
  CHECK_EQ(wakes.load(), 1);

  // An adapter thread completing a request also wakes the loop.
  fakes.screen.mode = FakeCapture::Mode::Manual;
  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const auto before = wakes.load();
  std::thread adapter([&] {
    fakes.screen.complete_open(fakes.screen.last_session(),
                               {SourceSlot::Screen, "w1", "W", ShareKind::Window, {}});
  });
  adapter.join();
  CHECK_EQ(wakes.load(), before + 1);

  client.pump();
  CHECK_EQ(client.state().scene.layout, Layout::CameraOnly);
  CHECK_EQ(client.state().source(SourceSlot::Screen).status, SourceStatus::Active);
}

OBSUNIX_TEST(redact_replaces_every_occurrence_and_ignores_an_empty_secret) {
  CHECK_EQ(redact("a SECRET b SECRET", "SECRET"), "a *** b ***");
  CHECK_EQ(redact("nothing here", "SECRET"), "nothing here");
  CHECK_EQ(redact("keep", ""), "keep");
}

OBSUNIX_TEST(command_names_carry_no_arguments) {
  CHECK_EQ(command_name(AddDestination{"n", "rtmp://h/a", "hunter2"}), "AddDestination");
  CHECK_EQ(command_name(StartBroadcast{}), "StartBroadcast");
  CHECK_EQ(command_name(SelectSource{SourceSlot::Camera, "cam0"}), "SelectSource");
}

OBSUNIX_TEST(the_contract_revision_is_published) {
  CHECK_EQ(std::string(kContractRevision), "obsunix-contract/6");
}
