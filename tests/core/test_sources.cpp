// Source lifecycle: selection, replacement, cancellation, loss, stale events.

#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::testing;

namespace {

struct Rig {
  FakeBackends fakes;
  Core core{fakes.adapters(), fakes.clock};
  HeadlessClient client{core};

  const SourceState& screen() const { return client.state().source(SourceSlot::Screen); }
  const SourceState& camera() const { return client.state().source(SourceSlot::Camera); }
  const SourceState& mic() const { return client.state().source(SourceSlot::Microphone); }

  // Selects a screen share and completes the open for `device`.
  SessionId open_screen(const char* device = "w1") {
    client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
    const auto session = fakes.screen.last_session();
    fakes.screen.complete_open(session, {SourceSlot::Screen, device, device, ShareKind::Window, {}});
    client.pump();
    return session;
  }
};

}  // namespace

OBSUNIX_TEST(select_screen_goes_opening_then_active) {
  Rig rig;
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});

  CHECK_EQ(rig.screen().status, SourceStatus::Opening);
  REQUIRE_EQ(rig.fakes.screen.opens.size(), 1u);
  CHECK(!rig.fakes.screen.opens[0].device_id.has_value());  // portal picker
  CHECK_EQ(rig.screen().pending_session, rig.fakes.screen.last_session());
  CHECK(!rig.screen().session);

  const auto session = rig.fakes.screen.last_session();
  rig.fakes.screen.complete_open(session, {SourceSlot::Screen, "w1", "Terminal", ShareKind::Window, {StreamIdentity{42u, 7u}}});
  rig.client.pump();

  CHECK_EQ(rig.screen().status, SourceStatus::Active);
  CHECK_EQ(rig.screen().session, session);
  CHECK(!rig.screen().pending_session);
  REQUIRE(rig.screen().descriptor.has_value());
  CHECK_EQ(rig.screen().descriptor->share_kind, ShareKind::Window);
  // Node id and object serial stay distinct values.
  CHECK_EQ(rig.screen().descriptor->stream.pipewire_node_id, std::optional<std::uint32_t>{42u});
  CHECK_EQ(rig.screen().descriptor->stream.pipewire_object_serial, std::optional<std::uint64_t>{7u});
  CHECK(rig.client.mirrors_core());
}

OBSUNIX_TEST(denied_first_open_fails_with_permission_denied) {
  Rig rig;
  rig.fakes.screen.mode = FakeCapture::Mode::Deny;
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});

  CHECK_EQ(rig.screen().status, SourceStatus::Failed);
  REQUIRE(rig.screen().reason.has_value());
  CHECK_EQ(rig.screen().reason->kind, ErrorKind::PermissionDenied);
  CHECK(!rig.screen().pending_session);

  // The user can select again.
  rig.fakes.screen.mode = FakeCapture::Mode::Succeed;
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK_EQ(rig.screen().status, SourceStatus::Active);
  CHECK(!rig.screen().reason.has_value());
}

OBSUNIX_TEST(cancelled_first_open_returns_to_disabled) {
  Rig rig;
  rig.fakes.screen.mode = FakeCapture::Mode::Cancel;
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK_EQ(rig.screen().status, SourceStatus::Disabled);
  REQUIRE(rig.screen().reason.has_value());
  CHECK_EQ(rig.screen().reason->kind, ErrorKind::Cancelled);
}

OBSUNIX_TEST(cancelled_replacement_keeps_the_current_source) {
  Rig rig;
  const auto first = rig.open_screen("w1");

  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK_EQ(rig.screen().status, SourceStatus::Active);  // still sharing w1
  CHECK(rig.screen().replacement_pending());
  const auto replacement = rig.fakes.screen.last_session();
  CHECK(replacement != first);

  rig.fakes.screen.cancel(replacement);
  rig.client.pump();

  CHECK_EQ(rig.screen().status, SourceStatus::Active);
  CHECK_EQ(rig.screen().session, first);
  CHECK(!rig.screen().pending_session);
  CHECK_EQ(rig.screen().descriptor->device_id, "w1");
  REQUIRE(rig.screen().reason.has_value());
  CHECK_EQ(rig.screen().reason->kind, ErrorKind::Cancelled);
  CHECK(!rig.fakes.screen.closed(first));  // never released
}

OBSUNIX_TEST(denied_replacement_keeps_the_current_source) {
  Rig rig;
  const auto first = rig.open_screen("w1");
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  rig.fakes.screen.fail(rig.fakes.screen.last_session(), {ErrorKind::PermissionDenied, "Denied"});
  rig.client.pump();

  CHECK_EQ(rig.screen().status, SourceStatus::Active);
  CHECK_EQ(rig.screen().session, first);
  CHECK_EQ(rig.screen().reason->kind, ErrorKind::PermissionDenied);
}

OBSUNIX_TEST(successful_replacement_releases_the_old_session_and_ignores_its_late_events) {
  Rig rig;
  const auto first = rig.open_screen("w1");
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const auto second = rig.fakes.screen.last_session();
  rig.fakes.screen.complete_open(second, {SourceSlot::Screen, "w2", "Browser", ShareKind::Window, {}});
  rig.client.pump();

  CHECK_EQ(rig.screen().session, second);
  CHECK_EQ(rig.screen().descriptor->device_id, "w2");
  CHECK(rig.fakes.screen.closed(first));

  // The old window closes after it was replaced: nothing changes.
  rig.client.clear_updates();
  rig.fakes.screen.lose(first, {ErrorKind::InputLost, "Window closed"});
  rig.client.pump();
  CHECK(rig.client.updates().empty());
  CHECK_EQ(rig.screen().status, SourceStatus::Active);
  CHECK_EQ(rig.screen().session, second);
}

OBSUNIX_TEST(selecting_again_supersedes_a_pending_open) {
  Rig rig;
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const auto stale = rig.fakes.screen.last_session();
  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const auto current = rig.fakes.screen.last_session();

  CHECK(rig.fakes.screen.closed(stale));
  CHECK_EQ(rig.screen().pending_session, current);

  rig.fakes.screen.complete_open(stale, {SourceSlot::Screen, "old", "Old", ShareKind::Display, {}});
  rig.client.pump();
  CHECK_EQ(rig.screen().status, SourceStatus::Opening);  // late grant ignored

  rig.fakes.screen.complete_open(current, {SourceSlot::Screen, "new", "New", ShareKind::Display, {}});
  rig.client.pump();
  CHECK_EQ(rig.screen().descriptor->device_id, "new");
}

OBSUNIX_TEST(lost_screen_is_unavailable_and_the_camera_continues) {
  Rig rig;
  const auto screen_session = rig.open_screen("w1");
  rig.client.issue(SelectSource{SourceSlot::Camera, std::string("cam0")});
  rig.fakes.camera.complete_open(rig.fakes.camera.last_session(), {SourceSlot::Camera, "cam0", "Webcam", ShareKind::Unknown, {}});
  rig.client.issue(SetLayout{Layout::ScreenWithCameraOverlay});
  CHECK(scene_visibility(rig.client.state()).screen);
  CHECK(scene_visibility(rig.client.state()).camera);

  rig.fakes.screen.lose(screen_session, {ErrorKind::InputLost, "The shared window was closed"});
  rig.client.pump();

  CHECK_EQ(rig.screen().status, SourceStatus::Unavailable);
  CHECK(!rig.screen().session);
  REQUIRE(rig.screen().reason.has_value());
  CHECK_EQ(rig.screen().reason->kind, ErrorKind::InputLost);
  CHECK(rig.screen().descriptor.has_value());  // so the UI can say what ended
  CHECK_EQ(rig.camera().status, SourceStatus::Active);
  CHECK(!scene_visibility(rig.client.state()).screen);
  CHECK(scene_visibility(rig.client.state()).camera);
}

OBSUNIX_TEST(remove_releases_an_active_source_and_cancels_a_pending_one) {
  Rig rig;
  const auto active = rig.open_screen("w1");
  rig.client.issue(RemoveSource{SourceSlot::Screen});
  CHECK_EQ(rig.screen().status, SourceStatus::Disabled);
  CHECK(rig.fakes.screen.closed(active));

  rig.client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const auto pending = rig.fakes.screen.last_session();
  rig.client.issue(RemoveSource{SourceSlot::Screen});
  CHECK_EQ(rig.screen().status, SourceStatus::Disabled);
  CHECK(rig.fakes.screen.closed(pending));

  rig.fakes.screen.complete_open(pending, {SourceSlot::Screen, "late", "Late", ShareKind::Display, {}});
  rig.client.pump();
  CHECK_EQ(rig.screen().status, SourceStatus::Disabled);  // late grant ignored
}

OBSUNIX_TEST(camera_and_microphone_require_a_device) {
  Rig rig;
  const auto cam = rig.client.issue(SelectSource{SourceSlot::Camera, std::nullopt});
  const auto mic = rig.client.issue(SelectSource{SourceSlot::Microphone, std::nullopt});
  CHECK(rig.client.rejection(cam).has_value());
  CHECK(rig.client.rejection(mic).has_value());
  CHECK(rig.fakes.camera.opens.empty());
  CHECK(rig.fakes.microphone.opens.empty());
}

OBSUNIX_TEST(microphone_loss_is_local_to_the_microphone) {
  Rig rig;
  rig.open_screen();
  rig.client.issue(SelectSource{SourceSlot::Microphone, std::string("mic0")});
  const auto mic_session = rig.fakes.microphone.last_session();
  rig.fakes.microphone.complete_open(mic_session, {SourceSlot::Microphone, "mic0", "USB mic", ShareKind::Unknown, {}});
  rig.client.pump();
  rig.fakes.microphone.lose(mic_session, {ErrorKind::InputLost, "Microphone unplugged"});
  rig.client.pump();

  CHECK_EQ(rig.mic().status, SourceStatus::Unavailable);
  CHECK_EQ(rig.screen().status, SourceStatus::Active);
}

OBSUNIX_TEST(list_sources_reports_available_devices) {
  Rig rig;
  rig.fakes.camera.available = {{SourceSlot::Camera, "cam0", "Webcam", ShareKind::Unknown, {}},
                                {SourceSlot::Camera, "cam1", "Capture card", ShareKind::Unknown, {}}};
  const auto id = rig.client.issue(ListSources{SourceSlot::Camera});

  REQUIRE_EQ(rig.client.updates().size(), 1u);
  const auto* listed = std::get_if<SourcesListed>(&rig.client.updates()[0].event);
  REQUIRE(listed != nullptr);
  CHECK_EQ(rig.client.updates()[0].cause, std::optional<CommandId>{id});
  CHECK_EQ(listed->sources.size(), 2u);
}

OBSUNIX_TEST(shutdown_releases_every_source_and_is_idempotent) {
  Rig rig;
  const auto active = rig.open_screen();
  rig.client.issue(SelectSource{SourceSlot::Camera, std::string("cam0")});
  const auto pending = rig.fakes.camera.last_session();

  rig.core.shutdown();
  CHECK(rig.fakes.screen.closed(active));
  CHECK(rig.fakes.camera.closed(pending));
  CHECK_EQ(rig.core.snapshot().source(SourceSlot::Screen).status, SourceStatus::Disabled);
  CHECK_EQ(rig.core.snapshot().source(SourceSlot::Camera).status, SourceStatus::Disabled);

  const auto closes = rig.fakes.screen.closes.size() + rig.fakes.camera.closes.size();
  const auto sequence = rig.core.snapshot().sequence;
  rig.core.shutdown();
  CHECK_EQ(rig.fakes.screen.closes.size() + rig.fakes.camera.closes.size(), closes);
  CHECK_EQ(rig.core.snapshot().sequence, sequence);
}
