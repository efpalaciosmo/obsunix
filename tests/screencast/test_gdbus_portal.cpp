#include <condition_variable>
#include <mutex>
#include <vector>

#include "fake_backends.hpp"
#include "mock_portal.hpp"
#include "obsunix/screencast/gdbus_portal.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::screencast;
using namespace obsunix::screencast::testing;

namespace {

class Outcome final : public PortalListener {
 public:
  enum class Kind { None, Granted, Cancelled, Failed, Closed };
  void granted(PortalGrant g) override { grant = std::move(g); set(Kind::Granted, {}); }  // before waking
  void cancelled() override { set(Kind::Cancelled, {}); }
  void failed(Reason r) override { set(Kind::Failed, std::move(r)); }
  void closed(Reason r) override { set(Kind::Closed, std::move(r)); }

  bool wait_for(std::size_t count, int ms = 3000) {
    std::unique_lock l(mu_);
    return cv_.wait_for(l, std::chrono::milliseconds(ms), [&] { return log_.size() >= count; });
  }
  std::vector<Kind> log() const { std::lock_guard l(mu_); return log_; }
  Reason reason() const { std::lock_guard l(mu_); return reason_; }
  PortalGrant grant;

 private:
  void set(Kind k, Reason r) {
    { std::lock_guard l(mu_); log_.push_back(k); reason_ = std::move(r); }
    cv_.notify_all();
  }
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::vector<Kind> log_;
  Reason reason_;
};

struct Rig {
  MockPortal mock;
  std::shared_ptr<PortalClient> client;
  std::shared_ptr<Outcome> outcome = std::make_shared<Outcome>();

  explicit Rig(MockPortal::Config config = {}) : mock(config) {
    GDBusPortalOptions options;
    options.connection = mock.connect();
    options.bus_name.clear();  // peer-to-peer: no bus name
    client = make_gdbus_portal_client(options);
    // The client holds its own reference.
    if (options.connection) g_object_unref(options.connection);
  }
};

using Kind = Outcome::Kind;

}  // namespace

OBSUNIX_TEST(gdbus_full_flow_grants_stream_and_a_usable_fd) {
  Rig rig;
  rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  REQUIRE(rig.outcome->log().front() == Kind::Granted);
  const auto& grant = rig.outcome->grant;
  REQUIRE_EQ(grant.streams.size(), 1u);
  CHECK_EQ(grant.streams[0].node_id, 42u);
  CHECK_EQ(grant.streams[0].kind, ShareKind::Window);
  CHECK_EQ(grant.streams[0].id, std::string("stream-1"));
  REQUIRE(grant.streams[0].size.has_value());
  CHECK_EQ(grant.streams[0].size->first, 800);
  CHECK_EQ(grant.streams[0].size->second, 600);
  CHECK(grant.pipewire_fd);
  CHECK(fd_is_open(grant.pipewire_fd.get()));

  // The calls arrived in protocol order, once each, with the options we promise.
  const auto calls = rig.mock.calls();
  REQUIRE_EQ(calls.size(), 4u);
  CHECK_EQ(calls[0], std::string("CreateSession"));
  CHECK_EQ(calls[1], std::string("SelectSources"));
  CHECK_EQ(calls[2], std::string("Start"));
  CHECK_EQ(calls[3], std::string("OpenPipeWireRemote"));
  CHECK_EQ(rig.mock.select_types(), 3u);  // monitors and windows
  CHECK(!rig.mock.select_multiple());
  CHECK(rig.mock.select_has_cursor_mode());
  CHECK_EQ(rig.mock.select_cursor_mode(), 2u);  // embedded cursor
}

OBSUNIX_TEST(gdbus_request_limits_source_types_and_cursor_to_what_the_portal_offers) {
  MockPortal::Config config;
  config.source_types = 1;  // monitors only
  config.cursor_modes = 0;  // no cursor mode support
  Rig rig(config);
  rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  CHECK_EQ(rig.mock.select_types(), 1u);
  CHECK(!rig.mock.select_has_cursor_mode());
}

OBSUNIX_TEST(gdbus_windows_only_unsupported_fails_before_picker) {
  MockPortal::Config config;
  config.source_types = 1;
  Rig rig(config);
  PortalRequest request;
  request.monitors = false;  // asks for windows only
  rig.client->begin(request, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  CHECK(rig.outcome->log().front() == Kind::Failed);
  CHECK_EQ(rig.outcome->reason().kind, ErrorKind::Unavailable);
  CHECK(!rig.mock.called("Start"));
}

OBSUNIX_TEST(gdbus_user_cancel_at_picker_reports_cancelled) {
  MockPortal::Config config;
  config.start = MockPortal::StartMode::UserCancel;
  Rig rig(config);
  rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  CHECK(rig.outcome->log().front() == Kind::Cancelled);
  CHECK(!rig.mock.called("OpenPipeWireRemote"));
  CHECK(rig.mock.wait_for_call("Session.Close"));  // the portal session is released
}

OBSUNIX_TEST(gdbus_refusal_reports_permission_denied) {
  MockPortal::Config config;
  config.start = MockPortal::StartMode::Deny;
  Rig rig(config);
  rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  CHECK(rig.outcome->log().front() == Kind::Failed);
  CHECK_EQ(rig.outcome->reason().kind, ErrorKind::PermissionDenied);
}

OBSUNIX_TEST(gdbus_close_during_picker_dismisses_it_and_reports_nothing) {
  MockPortal::Config config;
  config.start = MockPortal::StartMode::Hang;
  Rig rig(config);
  const auto handle = rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.mock.wait_for_call("Start"));
  rig.client->close(handle);
  CHECK(rig.mock.wait_for_call("Request.Close"));
  CHECK(rig.mock.wait_for_call("Session.Close"));
  rig.client->close(handle);  // idempotent
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK_EQ(rig.outcome->log().size(), 0u);
  CHECK(!rig.mock.called("OpenPipeWireRemote"));
}

OBSUNIX_TEST(gdbus_session_closed_by_the_desktop_reports_closed) {
  Rig rig;
  rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  rig.mock.end_share();
  REQUIRE(rig.outcome->wait_for(2));
  CHECK(rig.outcome->log()[1] == Kind::Closed);
  CHECK_EQ(rig.outcome->reason().kind, ErrorKind::InputLost);
}

OBSUNIX_TEST(gdbus_close_after_grant_closes_the_portal_session_once) {
  Rig rig;
  const auto handle = rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  rig.client->close(handle);
  CHECK(rig.mock.wait_for_call("Session.Close"));
  rig.client->close(handle);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  int closes = 0;
  for (auto& c : rig.mock.calls()) closes += c == "Session.Close";
  CHECK_EQ(closes, 1);
}

OBSUNIX_TEST(gdbus_missing_service_reports_unavailable) {
  MockPortal::Config config;
  config.export_screencast = false;  // the bus has no portal object
  Rig rig(config);
  rig.client->begin(PortalRequest{}, rig.outcome);
  REQUIRE(rig.outcome->wait_for(1));
  CHECK(rig.outcome->log().front() == Kind::Failed);
  CHECK_EQ(rig.outcome->reason().kind, ErrorKind::Unavailable);
}

OBSUNIX_TEST(gdbus_two_flows_run_independently) {
  Rig rig;
  auto second = std::make_shared<Outcome>();
  rig.client->begin(PortalRequest{}, rig.outcome);
  rig.client->begin(PortalRequest{}, second);
  REQUIRE(rig.outcome->wait_for(1));
  REQUIRE(second->wait_for(1));
  CHECK(rig.outcome->log().front() == Kind::Granted);
  CHECK(second->log().front() == Kind::Granted);
  CHECK(rig.outcome->grant.pipewire_fd.get() != second->grant.pipewire_fd.get());
}

OBSUNIX_TEST(gdbus_destroying_the_client_with_a_pending_picker_is_clean) {
  MockPortal::Config config;
  config.start = MockPortal::StartMode::Hang;
  auto outcome = std::make_shared<Outcome>();
  {
    Rig rig(config);
    rig.client->begin(PortalRequest{}, outcome);
    REQUIRE(rig.mock.wait_for_call("Start"));
  }
  CHECK_EQ(outcome->log().size(), 0u);
}
