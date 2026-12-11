#include <algorithm>
#include <string>
#include <vector>

#include "fake_backends.hpp"
#include "obsunix/obsunix.hpp"
#include "obsunix/screencast/screencast_adapter.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::screencast;
using namespace obsunix::screencast::testing;

namespace {

// Records what the adapter reports to the core.
class CaptureLog final : public CaptureEvents {
 public:
  struct Event {
    enum Kind { Opened, Cancelled, Failed, Lost } kind;
    SessionId session;
    SourceDescriptor descriptor;
    Reason reason;
  };
  void opened(SessionId s, SourceDescriptor d) override { push({Event::Opened, s, std::move(d), {}}); }
  void cancelled(SessionId s) override { push({Event::Cancelled, s, {}, {}}); }
  void failed(SessionId s, Reason r) override { push({Event::Failed, s, {}, std::move(r)}); }
  void lost(SessionId s, Reason r) override { push({Event::Lost, s, {}, std::move(r)}); }

  std::vector<Event> events() const { std::lock_guard l(mu_); return events_; }
  std::size_t count() const { std::lock_guard l(mu_); return events_.size(); }
  Event last() const { std::lock_guard l(mu_); return events_.back(); }

 private:
  void push(Event e) { std::lock_guard l(mu_); events_.push_back(std::move(e)); }
  mutable std::mutex mu_;
  std::vector<Event> events_;
};

class RecordingSink final : public VideoSink {
 public:
  struct Frame { SourceSlot slot; SessionId session; MediaTime pts; };
  void on_video_frame(SourceSlot slot, SessionId session, const VideoFrame& f) override {
    std::lock_guard l(mu_);
    frames_.push_back({slot, session, f.pts});
  }
  std::vector<Frame> frames() const { std::lock_guard l(mu_); return frames_; }

 private:
  mutable std::mutex mu_;
  std::vector<Frame> frames_;
};

struct Rig {
  std::shared_ptr<FakePortal> portal = std::make_shared<FakePortal>();
  std::shared_ptr<FakeReceivers> receivers = std::make_shared<FakeReceivers>();
  RecordingSink sink;
  CaptureLog events;
  std::unique_ptr<CaptureAdapter> adapter;

  Rig() {
    ScreenCastDeps deps;
    deps.portal = portal;
    deps.receivers = receivers;
    deps.sink = &sink;
    adapter = make_screencast_adapter(std::move(deps));
  }

  void open(SessionId s) { adapter->open(OpenRequest{SourceSlot::Screen, s, std::nullopt}, events); }
};

PortalStream window_stream(std::uint32_t node = 42) {
  PortalStream s;
  s.node_id = node;
  s.kind = ShareKind::Window;
  s.size = {{1280, 720}};
  return s;
}

constexpr SessionId kS1{1};
constexpr SessionId kS2{2};

}  // namespace

OBSUNIX_TEST(screen_open_succeeds_and_frames_flow) {
  Rig rig;
  rig.receivers->auto_connect = false;
  rig.open(kS1);
  CHECK_EQ(rig.events.count(), 0u);  // the picker is showing; nothing reported yet
  CHECK_EQ(rig.portal->requests.size(), 1u);

  int fd = -1;
  rig.portal->grant(rig.portal->last(), {window_stream(42)}, new_remote(&fd));
  REQUIRE_EQ(rig.receivers->receivers.size(), 1u);
  CHECK_EQ(rig.receivers->at(0)->call.node, 42u);
  CHECK_EQ(rig.receivers->at(0)->call.fd, fd);
  CHECK_EQ(rig.events.count(), 0u);  // not open until the stream negotiated a format

  // A frame before the format is negotiated is dropped.
  rig.receivers->at(0)->send_frame(std::chrono::milliseconds(1));
  CHECK_EQ(rig.sink.frames().size(), 0u);

  rig.receivers->at(0)->connected();
  REQUIRE_EQ(rig.events.count(), 1u);
  const auto opened = rig.events.last();
  CHECK(opened.kind == CaptureLog::Event::Opened);
  CHECK_EQ(opened.session, kS1);
  CHECK_EQ(opened.descriptor.slot, SourceSlot::Screen);
  CHECK_EQ(opened.descriptor.share_kind, ShareKind::Window);
  CHECK_EQ(opened.descriptor.stream.pipewire_node_id, std::optional<std::uint32_t>(42));
  CHECK(!opened.descriptor.stream.pipewire_object_serial.has_value());  // node id is not a serial
  CHECK(opened.descriptor.label.find("64x32") != std::string::npos);

  rig.receivers->at(0)->send_frame(std::chrono::milliseconds(5));
  rig.receivers->at(0)->send_frame(std::chrono::milliseconds(21));
  const auto frames = rig.sink.frames();
  REQUIRE_EQ(frames.size(), 2u);
  CHECK_EQ(frames[0].session, kS1);
  CHECK_EQ(frames[0].slot, SourceSlot::Screen);
  CHECK_EQ(frames[1].pts, MediaTime(std::chrono::milliseconds(21)));
}

OBSUNIX_TEST(screen_portal_denied_reports_permission_denied) {
  Rig rig;
  rig.open(kS1);
  const auto h = rig.portal->last();
  rig.portal->fail(h, {ErrorKind::PermissionDenied, "denied"});
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Failed);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::PermissionDenied);
  CHECK(wait_until([&] { return rig.portal->closed(h); }));  // portal side released
}

OBSUNIX_TEST(screen_picker_cancelled_reports_cancelled_and_releases) {
  Rig rig;
  rig.open(kS1);
  const auto h = rig.portal->last();
  rig.portal->cancel(h);
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Cancelled);
  CHECK(wait_until([&] { return rig.portal->closed(h); }));
}

OBSUNIX_TEST(screen_grant_without_stream_or_fd_fails_and_closes_fd) {
  Rig rig;
  rig.open(kS1);
  int fd = -1;
  rig.portal->grant(rig.portal->last(), {}, new_remote(&fd));  // no streams
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Failed);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::Unavailable);
  CHECK(!fd_is_open(fd));
  CHECK_EQ(rig.receivers->receivers.size(), 0u);
}

OBSUNIX_TEST(screen_lost_share_after_open_reports_lost_and_releases_everything) {
  Rig rig;
  rig.receivers->auto_connect = true;
  rig.open(kS1);
  const auto h = rig.portal->last();
  int fd = -1;
  rig.portal->grant(h, {window_stream()}, new_remote(&fd));
  REQUIRE_EQ(rig.events.count(), 1u);  // opened
  auto* receiver = rig.receivers->at(0);
  receiver->send_frame(std::chrono::milliseconds(1));

  rig.portal->end_share(h);  // the user pressed "stop sharing"
  REQUIRE_EQ(rig.events.count(), 2u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Lost);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::InputLost);
  CHECK(wait_until([&] { return !rig.receivers->alive(0); }));
  CHECK(!fd_is_open(fd));
  CHECK(rig.portal->closed(h));
}

OBSUNIX_TEST(screen_stream_ending_after_open_reports_lost) {
  Rig rig;
  rig.receivers->auto_connect = true;
  rig.open(kS1);
  rig.portal->grant(rig.portal->last(), {window_stream()}, [] { int fd; return new_remote(&fd); }());
  REQUIRE_EQ(rig.events.count(), 1u);
  rig.receivers->at(0)->end({ErrorKind::InputLost, "node removed"});
  REQUIRE_EQ(rig.events.count(), 2u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Lost);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::InputLost);
  rig.receivers->at(0)->end({ErrorKind::InputLost, "again"});  // reported only once
  CHECK_EQ(rig.events.count(), 2u);
}

OBSUNIX_TEST(screen_stream_failing_before_open_reports_failed_not_lost) {
  Rig rig;
  rig.open(kS1);
  int fd = -1;
  rig.portal->grant(rig.portal->last(), {window_stream()}, new_remote(&fd));
  rig.receivers->at(0)->end({ErrorKind::Unavailable, "no PipeWire"});
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Failed);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::Unavailable);
  CHECK(wait_until([&] { return !fd_is_open(fd); }));
}

OBSUNIX_TEST(screen_close_while_picker_pending_releases_and_reports_nothing) {
  Rig rig;
  rig.open(kS1);
  const auto h = rig.portal->last();
  rig.adapter->close(kS1);
  CHECK(rig.portal->closed(h));  // synchronous: the picker is dismissed before close() returns
  // The portal may still answer once from a thread that raced with close().
  int fd = -1;
  rig.portal->grant(h, {window_stream()}, new_remote(&fd));
  rig.portal->cancel(h);
  rig.portal->fail(h, {ErrorKind::Internal, "late"});
  CHECK_EQ(rig.events.count(), 0u);
  CHECK(!fd_is_open(fd));  // a grant that arrives after close() does not leak the descriptor
  CHECK_EQ(rig.receivers->receivers.size(), 0u);
}

OBSUNIX_TEST(screen_close_after_open_disconnects_synchronously_and_stops_frames) {
  Rig rig;
  rig.receivers->auto_connect = true;
  rig.open(kS1);
  const auto h = rig.portal->last();
  int fd = -1;
  rig.portal->grant(h, {window_stream()}, new_remote(&fd));
  auto* receiver = rig.receivers->at(0);
  receiver->send_frame(std::chrono::milliseconds(1));
  CHECK_EQ(rig.sink.frames().size(), 1u);

  rig.adapter->close(kS1);
  CHECK(!rig.receivers->alive(0));  // receiver destroyed before close() returned
  CHECK(!fd_is_open(fd));
  CHECK(rig.portal->closed(h));
  CHECK_EQ(rig.events.count(), 1u);  // only the original opened
  rig.adapter->close(kS1);           // idempotent
  rig.adapter->close(SessionId{99}); // unknown session
  CHECK_EQ(rig.portal->close_calls(h), 1);
}

OBSUNIX_TEST(screen_replacement_runs_two_sessions_independently) {
  Rig rig;
  rig.receivers->auto_connect = true;
  rig.open(kS1);
  const auto h1 = rig.portal->last();
  int fd1 = -1, fd2 = -1;
  rig.portal->grant(h1, {window_stream(10)}, new_remote(&fd1));
  REQUIRE_EQ(rig.events.count(), 1u);

  rig.open(kS2);  // replacement while S1 keeps streaming
  const auto h2 = rig.portal->last();
  CHECK(!rig.portal->closed(h1));
  rig.receivers->at(0)->send_frame(std::chrono::milliseconds(2));

  rig.portal->cancel(h2);  // the user dismissed the second picker
  REQUIRE_EQ(rig.events.count(), 2u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Cancelled);
  CHECK_EQ(rig.events.last().session, kS2);
  CHECK(rig.receivers->alive(0));  // S1 untouched
  CHECK(fd_is_open(fd1));

  rig.open(SessionId{3});
  rig.portal->grant(rig.portal->last(), {window_stream(11)}, new_remote(&fd2));
  REQUIRE_EQ(rig.events.count(), 3u);
  CHECK_EQ(rig.events.last().session, SessionId{3});
  rig.adapter->close(kS1);  // the core releases the replaced source
  CHECK(!rig.receivers->alive(0));
  CHECK(rig.receivers->alive(1));
  CHECK(!fd_is_open(fd1));
  CHECK(fd_is_open(fd2));
  rig.receivers->at(1)->send_frame(std::chrono::milliseconds(9));
  const auto frames = rig.sink.frames();
  CHECK_EQ(frames.back().session, SessionId{3});
}

OBSUNIX_TEST(screen_adapter_destruction_releases_open_sessions) {
  int fd = -1;
  std::shared_ptr<FakePortal> portal;
  std::shared_ptr<FakeReceivers> receivers;
  {
    Rig rig;
    rig.receivers->auto_connect = true;
    rig.open(kS1);
    rig.portal->grant(rig.portal->last(), {window_stream()}, new_remote(&fd));
    portal = rig.portal;
    receivers = rig.receivers;
    CHECK(fd_is_open(fd));
  }
  CHECK(!fd_is_open(fd));
  CHECK(!receivers->alive(0));
  CHECK(portal->closed(portal->last()));
}

OBSUNIX_TEST(screen_other_slots_are_unavailable) {
  Rig rig;
  rig.adapter->open(OpenRequest{SourceSlot::Camera, kS1, std::string("cam0")}, rig.events);
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Failed);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::Unavailable);
  CHECK_EQ(rig.portal->requests.size(), 0u);
  CHECK(rig.adapter->list_sources(SourceSlot::Screen).empty());  // the portal picker chooses
}

OBSUNIX_TEST(screen_adapter_drives_core_through_grant_cancel_and_loss) {
  obsunix::testing::FakeBackends fakes;
  Rig rig;
  rig.receivers->auto_connect = true;
  CoreAdapters adapters{*rig.adapter, fakes.camera, fakes.microphone, fakes.recording, fakes.streaming};
  Core core(adapters, fakes.clock);
  obsunix::testing::HeadlessClient client(core);

  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK_EQ(client.state().source(SourceSlot::Screen).status, SourceStatus::Opening);
  int fd1 = -1;
  const auto h1 = rig.portal->last();
  rig.portal->grant(h1, {window_stream(7)}, new_remote(&fd1));
  core.pump();
  const auto first = client.state().source(SourceSlot::Screen);
  CHECK_EQ(first.status, SourceStatus::Active);
  CHECK_EQ(first.descriptor->share_kind, ShareKind::Window);

  // A replacement the user cancels keeps the current source, still streaming.
  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK(client.state().source(SourceSlot::Screen).replacement_pending());
  rig.portal->cancel(rig.portal->last());
  core.pump();
  CHECK_EQ(client.state().source(SourceSlot::Screen).status, SourceStatus::Active);
  CHECK(client.state().source(SourceSlot::Screen).reason.has_value());
  CHECK(fd_is_open(fd1));

  // Loss of the share is reflected as an unavailable source.
  rig.portal->end_share(h1);
  core.pump();
  const auto lost = client.state().source(SourceSlot::Screen);
  CHECK_EQ(lost.status, SourceStatus::Unavailable);
  CHECK_EQ(lost.reason->kind, ErrorKind::InputLost);
  CHECK(client.mirrors_core());
}

OBSUNIX_TEST(each_open_names_the_window_the_picker_belongs_to) {
  auto portal = std::make_shared<FakePortal>();
  std::string window;
  ScreenCastDeps deps;
  deps.portal = portal;
  deps.receivers = std::make_shared<FakeReceivers>();
  deps.parent_window = [&window] { return window; };
  CaptureLog events;
  auto adapter = make_screencast_adapter(std::move(deps));

  adapter->open(OpenRequest{SourceSlot::Screen, kS1, std::nullopt}, events);
  window = "wayland:handle";  // the compositor exported the window meanwhile
  adapter->open(OpenRequest{SourceSlot::Screen, kS2, std::nullopt}, events);
  REQUIRE_EQ(portal->requests.size(), 2u);
  CHECK(portal->requests[0].parent_window.empty());
  CHECK_EQ(portal->requests[1].parent_window, std::string("wayland:handle"));
}
