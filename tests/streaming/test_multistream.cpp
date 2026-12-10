// Several destinations at once: a simulated distributor with both canvases and
// one loopback server per destination.

#include <fcntl.h>
#include <gst/gst.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

#include "event_log.hpp"
#include "flv_decode.hpp"
#include "obsunix/streaming/rtmp_streaming.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "rtmp_test_server.hpp"
#include "synthetic_distributor.hpp"

using namespace obsunix;
using namespace obsunix::streaming;
using namespace obsunix::streaming::testing;
using namespace std::chrono_literals;

namespace {

constexpr SessionId kFirst{1}, kSecond{2}, kThird{3}, kFourth{4};
constexpr const char* kKey = "synthetic-key-multistream-4411";

using SteadyTime = std::chrono::steady_clock::time_point;

StreamRequest request(std::uint16_t port, SessionId id, CanvasId canvas = CanvasId::Horizontal,
                      const std::string& key = kKey) {
  return {id, "rtmp://127.0.0.1:" + std::to_string(port) + "/live", key, DestinationId{id.value}, canvas};
}

RtmpOptions options() {
  RtmpOptions o;
  o.connect_timeout = 3s;
  o.stall_timeout = 2s;
  o.stop_timeout = 500ms;
  o.reconnect_initial_delay = 100ms;
  o.reconnect_max_delay = 400ms;
  return o;
}

bool wait_until(auto condition, std::chrono::milliseconds timeout = 8s) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < end) {
    if (condition()) return true;
    std::this_thread::sleep_for(5ms);
  }
  return condition();
}

std::size_t video_messages(const RtmpTestServer& server, int connection = 0) {
  std::size_t n = 0;
  for (const auto& m : server.media()) n += m.video && (connection == 0 || m.connection == connection);
  return n;
}

// Nothing is missing from the video one connection received: consecutive
// frames are one frame period apart, and none took long to arrive. (flvmux
// nudges a timestamp by a few milliseconds to keep it after the last audio; a
// lost frame would double the 33 ms step.)
void check_continuous(const RtmpTestServer& server) {
  std::optional<MediaMessage> previous;
  std::uint32_t largest_step = 0;
  std::chrono::steady_clock::duration largest_wait{};
  for (const auto& m : server.media()) {
    if (!m.video || m.payload.size() < 2 || m.payload[1] != 1) continue;  // pictures only
    if (previous) {
      largest_step = std::max(largest_step, m.timestamp - previous->timestamp);
      largest_wait = std::max(largest_wait, m.arrived - previous->arrived);
    }
    previous = m;
  }
  CHECK(largest_step < 50);
  CHECK(largest_wait < 700ms);
}

// A connection opens with the video configuration and then a keyframe at zero.
void check_starts_decodable(const RtmpTestServer& server, int connection) {
  std::vector<MediaMessage> video;
  for (const auto& m : server.media()) {
    if (m.video && m.connection == connection) video.push_back(m);
  }
  REQUIRE(video.size() >= 2);
  CHECK(video[0].payload.size() > 2 && video[0].payload[1] == 0);  // AVC sequence header
  CHECK(video[1].payload.size() > 2 && (video[1].payload[0] >> 4) == 1);
  CHECK(video[1].timestamp == 0);
}

void check_picture(const RtmpTestServer& server, int connection, CanvasId canvas) {
  const auto decoded = decode_flv(server.flv(connection));
  REQUIRE(decoded.ok);
  REQUIRE(decoded.pictures.size() >= 8);
  const auto picture = decoded.pictures.back();
  if (canvas == CanvasId::Horizontal) {
    CHECK(picture.width == 320 && picture.height == 180);
    CHECK(picture.r > 180 && picture.g < 60 && picture.b < 60);
  } else {
    CHECK(picture.width == 180 && picture.height == 320);
    CHECK(picture.b > 180 && picture.g < 60 && picture.r < 60);
  }
  CHECK(decoded.sample_rate == 48000);
  CHECK(decoded.audio_rms(0.1, 0.5) > 0.05);
}

// Everything the process writes to a log while this exists.
class LogCapture {
 public:
  LogCapture() {
    file_ = std::tmpfile();
    std::fflush(nullptr);
    saved_out_ = ::dup(1);
    saved_err_ = ::dup(2);
    ::dup2(::fileno(file_), 1);
    ::dup2(::fileno(file_), 2);
    ::setenv("G_MESSAGES_DEBUG", "all", 1);
    previous_threshold_ = gst_debug_get_default_threshold();
    gst_debug_add_log_function(&LogCapture::write, this, nullptr);
    gst_debug_set_default_threshold(GST_LEVEL_LOG);
  }
  ~LogCapture() { finish(); }

  std::string finish() {
    if (!file_) return {};
    gst_debug_set_default_threshold(previous_threshold_);
    gst_debug_remove_log_function_by_data(this);
    std::fflush(nullptr);
    ::dup2(saved_out_, 1);
    ::dup2(saved_err_, 2);
    ::close(saved_out_);
    ::close(saved_err_);
    ::unsetenv("G_MESSAGES_DEBUG");
    std::string text;
    std::rewind(file_);
    char buffer[4096];
    for (std::size_t n; (n = std::fread(buffer, 1, sizeof buffer, file_)) > 0;) text.append(buffer, n);
    std::fclose(file_);
    file_ = nullptr;
    return text + gst_;
  }

 private:
  static void write(GstDebugCategory* category, GstDebugLevel, const gchar*, const gchar*, gint, GObject*,
                    GstDebugMessage* message, gpointer self) {
    auto& capture = *static_cast<LogCapture*>(self);
    const char* text = gst_debug_message_get(message);
    std::lock_guard lock(capture.mutex_);
    capture.gst_ += gst_debug_category_get_name(category);
    capture.gst_ += ' ';
    if (text) capture.gst_ += text;
    capture.gst_ += '\n';
  }

  std::FILE* file_ = nullptr;
  int saved_out_ = -1, saved_err_ = -1;
  GstDebugLevel previous_threshold_ = GST_LEVEL_NONE;
  std::mutex mutex_;
  std::string gst_;
};

}  // namespace

OBSUNIX_TEST(cutting_one_destination_leaves_the_others_receiving_and_it_reconnects) {
  RtmpTestServer cut, steady, vertical;
  REQUIRE(cut.ok() && steady.ok() && vertical.ok());
  SyntheticDistributor distributor;
  REQUIRE(distributor.ok());
  EventLog log;
  auto adapter = make_rtmp_streaming(distributor, options());
  adapter->start(request(cut.port(), kFirst), log);
  adapter->start(request(steady.port(), kSecond), log);
  adapter->start(request(vertical.port(), kThird, CanvasId::Vertical), log);
  for (const auto id : {kFirst, kSecond, kThird}) REQUIRE(log.wait_state(id, "live"));
  REQUIRE(wait_until([&] { return video_messages(cut) >= 20 && video_messages(steady) >= 20 &&
                                  video_messages(vertical) >= 20; }));

  // The network drops and the destination keeps refusing for a few attempts.
  cut.set_mode(ServerMode::RejectPublish);
  const auto steady_before = video_messages(steady);
  const auto vertical_before = video_messages(vertical);
  cut.drop_connections();
  REQUIRE(log.wait_state(kFirst, "reconnecting"));
  REQUIRE(wait_until([&] { return cut.snapshot().connections >= 4; }));
  cut.set_mode(ServerMode::Accept);
  REQUIRE(log.wait_state(kFirst, "live", 2));
  const int again = cut.snapshot().connections;
  REQUIRE(wait_until([&] { return video_messages(cut, again) >= 45; }));

  CHECK(video_messages(steady) > steady_before + 30);
  CHECK(video_messages(vertical) > vertical_before + 30);
  CHECK(log.states(kFirst) == (std::vector<std::string>{"live", "reconnecting", "live"}));
  CHECK(log.states(kSecond) == std::vector<std::string>{"live"});
  CHECK(log.states(kThird) == std::vector<std::string>{"live"});
  CHECK(steady.snapshot().connections == 1);
  CHECK(vertical.snapshot().connections == 1);
  // One subscription per connection: only the cut destination took new ones.
  CHECK(distributor.subscriptions(CanvasId::Horizontal) == 1 + again);
  CHECK(distributor.subscriptions(CanvasId::Vertical) == 1);
  for (const auto& event : log.snapshot()) {
    if (event.reason) CHECK(event.reason->message.find(kKey) == std::string::npos);
  }

  for (const auto id : {kFirst, kSecond, kThird}) adapter->stop(id);
  for (const auto id : {kFirst, kSecond, kThird}) REQUIRE(log.wait_state(id, "stopped"));
  CHECK(distributor.idle());
  check_continuous(steady);
  check_continuous(vertical);
  check_starts_decodable(cut, again);
  check_picture(cut, again, CanvasId::Horizontal);
  check_picture(steady, 1, CanvasId::Horizontal);
  check_picture(vertical, 1, CanvasId::Vertical);
}

OBSUNIX_TEST(retries_double_up_to_the_cap_and_start_over_after_a_stable_connection) {
  RtmpTestServer server;
  REQUIRE(server.ok());
  SyntheticDistributor distributor;
  EventLog log;
  auto o = options();
  o.reconnect_reset_after = 600ms;
  auto adapter = make_rtmp_streaming(distributor, o);
  adapter->start(request(server.port(), kFirst), log);
  REQUIRE(log.wait_state(kFirst, "live"));

  server.set_mode(ServerMode::RejectPublish);
  const auto cut = std::chrono::steady_clock::now();
  server.drop_connections();
  REQUIRE(wait_until([&] { return server.snapshot().connections >= 7; }));
  server.set_mode(ServerMode::Accept);
  auto times = server.connection_times();
  const std::chrono::milliseconds expected[] = {100ms, 200ms, 400ms, 400ms, 400ms, 400ms};
  SteadyTime previous = cut;
  for (std::size_t i = 0; i < std::size(expected); ++i) {
    const auto waited = times[i + 1] - previous;
    CHECK(waited >= expected[i] - 5ms);
    CHECK(waited < expected[i] + 500ms);  // without the cap the last would be 3.2 s
    previous = times[i + 1];
  }

  REQUIRE(log.wait_state(kFirst, "live", 2));
  std::this_thread::sleep_for(900ms);
  const auto connections = server.snapshot().connections;
  const auto second_cut = std::chrono::steady_clock::now();
  server.drop_connections();
  REQUIRE(log.wait_state(kFirst, "live", 3));
  times = server.connection_times();
  REQUIRE(times.size() > static_cast<std::size_t>(connections));
  CHECK(times[connections] - second_cut < 350ms);  // 100 ms again, not 400 ms
  adapter->stop(kFirst);
  REQUIRE(log.wait_state(kFirst, "stopped"));
}

OBSUNIX_TEST(a_destination_that_never_went_live_fails_once_without_disturbing_a_live_one) {
  RtmpTestServer good;
  RtmpTestServer bad_publish(ServerMode::RejectPublish);
  RtmpTestServer bad_application(ServerMode::RejectConnect);
  REQUIRE(good.ok() && bad_publish.ok() && bad_application.ok());
  std::uint16_t closed_port = 0;
  {
    RtmpTestServer gone;
    closed_port = gone.port();
  }
  SyntheticDistributor distributor;
  EventLog log;
  auto adapter = make_rtmp_streaming(distributor, options());
  adapter->start(request(good.port(), kFirst), log);
  REQUIRE(log.wait_state(kFirst, "live"));
  adapter->start(request(bad_publish.port(), kSecond), log);
  adapter->start(request(bad_application.port(), kThird), log);
  adapter->start(request(closed_port, kFourth, CanvasId::Vertical), log);
  for (const auto id : {kSecond, kThird, kFourth}) REQUIRE(log.wait_state(id, "failed"));
  const auto before = video_messages(good);
  std::this_thread::sleep_for(700ms);  // longer than any backoff in these options
  for (const auto id : {kSecond, kThird, kFourth}) {
    CHECK(log.states(id) == std::vector<std::string>{"failed"});
  }
  CHECK(bad_publish.snapshot().connections == 1);
  CHECK(bad_application.snapshot().connections == 1);
  CHECK(log.states(kFirst) == std::vector<std::string>{"live"});
  CHECK(video_messages(good) > before + 10);
  adapter->stop(kFirst);
  REQUIRE(log.wait_state(kFirst, "stopped"));
  check_continuous(good);
}

OBSUNIX_TEST(stop_works_while_connecting_live_and_reconnecting) {
  RtmpTestServer connecting(ServerMode::SilentHandshake);
  RtmpTestServer live, waiting, attempting;
  REQUIRE(connecting.ok() && live.ok() && waiting.ok() && attempting.ok());
  SyntheticDistributor distributor;
  EventLog log;
  auto o = options();
  o.connect_timeout = 20s;
  auto adapter = make_rtmp_streaming(distributor, o);
  auto slow = o;
  slow.reconnect_initial_delay = 60s;
  slow.reconnect_max_delay = 60s;
  auto slow_adapter = make_rtmp_streaming(distributor, slow);

  adapter->start(request(connecting.port(), kFirst), log);
  adapter->start(request(live.port(), kSecond), log);
  slow_adapter->start(request(waiting.port(), kThird), log);  // will sit in its backoff
  adapter->start(request(attempting.port(), kFourth), log);   // will hang in a retry
  for (const auto id : {kSecond, kThird, kFourth}) REQUIRE(log.wait_state(id, "live"));
  attempting.set_mode(ServerMode::SilentHandshake);
  attempting.drop_connections();
  waiting.drop_connections();
  for (const auto id : {kThird, kFourth}) REQUIRE(log.wait_state(id, "reconnecting"));
  REQUIRE(wait_until([&] { return attempting.snapshot().connections >= 2 &&
                                  connecting.snapshot().connections >= 1; }));

  const auto started = std::chrono::steady_clock::now();
  adapter->stop(kFirst);
  adapter->stop(kSecond);
  slow_adapter->stop(kThird);
  adapter->stop(kFourth);
  adapter->stop(SessionId{99});  // unknown: ignored
  for (const auto id : {kFirst, kSecond, kThird, kFourth}) REQUIRE(log.wait_state(id, "stopped", 1, 3s));
  CHECK(std::chrono::steady_clock::now() - started < 2s);
  CHECK(distributor.idle());
  CHECK(log.states(kFirst) == std::vector<std::string>{"stopped"});
  CHECK(log.states(kSecond) == (std::vector<std::string>{"live", "stopped"}));
  CHECK(log.states(kThird) == (std::vector<std::string>{"live", "reconnecting", "stopped"}));
  CHECK(log.states(kFourth) == (std::vector<std::string>{"live", "reconnecting", "stopped"}));
  CHECK(waiting.snapshot().connections == 1);
}

OBSUNIX_TEST(a_stalled_destination_reconnects_without_delaying_the_others) {
  RtmpTestServer stalled(ServerMode::StopReading);
  RtmpTestServer healthy;
  REQUIRE(stalled.ok() && healthy.ok());
  SyntheticDistributor distributor(128 * 1024);  // about 4 MB/s of vertical video
  EventLog log;
  auto o = options();
  o.max_queued_duration = 1s;
  auto adapter = make_rtmp_streaming(distributor, o);
  adapter->start(request(healthy.port(), kFirst), log);
  adapter->start(request(stalled.port(), kSecond, CanvasId::Vertical), log);
  REQUIRE(log.wait_state(kFirst, "live"));
  REQUIRE(log.wait_state(kSecond, "live"));
  REQUIRE(log.wait_state(kSecond, "reconnecting", 1, 15s));
  CHECK(log.states(kFirst) == std::vector<std::string>{"live"});
  // Stop with the retry blocked on its socket too.
  REQUIRE(log.wait_state(kSecond, "live", 2));
  std::this_thread::sleep_for(300ms);
  const auto started = std::chrono::steady_clock::now();
  adapter.reset();
  CHECK(std::chrono::steady_clock::now() - started < 3s);
  CHECK(log.wait_state(kFirst, "stopped", 1, 0ms));
  CHECK(log.wait_state(kSecond, "stopped", 1, 0ms));
  CHECK(distributor.idle());
  check_continuous(healthy);
}

OBSUNIX_TEST(destroying_the_adapter_with_many_sessions_does_not_hang) {
  RtmpTestServer live, handshake(ServerMode::SilentHandshake), unanswered(ServerMode::SilentPublish),
      deaf(ServerMode::StopReading), flaky;
  REQUIRE(live.ok() && handshake.ok() && unanswered.ok() && deaf.ok() && flaky.ok());
  SyntheticDistributor distributor;
  EventLog log;
  auto o = options();
  o.connect_timeout = 30s;
  o.max_queued_duration = 30s;
  o.reconnect_initial_delay = 30s;
  o.reconnect_max_delay = 30s;
  o.stop_timeout = 2s;
  std::vector<SessionId> all, reconnecting;
  auto adapter = make_rtmp_streaming(distributor, o);
  std::uint64_t next = 1;
  for (int round = 0; round < 4; ++round) {
    for (const RtmpTestServer* server : {&live, &handshake, &unanswered, &deaf, &flaky}) {
      const SessionId id{next++};
      all.push_back(id);
      if (server == &flaky) reconnecting.push_back(id);
      adapter->start(request(server->port(), id, round % 2 ? CanvasId::Vertical : CanvasId::Horizontal), log);
    }
  }
  for (const auto id : reconnecting) REQUIRE(log.wait_state(id, "live"));
  flaky.drop_connections();
  for (const auto id : reconnecting) REQUIRE(log.wait_state(id, "reconnecting"));
  REQUIRE(wait_until([&] { return unanswered.snapshot().publish_seen && handshake.snapshot().connections == 4; }));

  const auto started = std::chrono::steady_clock::now();
  adapter.reset();
  // Sessions close together: one after another would take over 8 s.
  CHECK(std::chrono::steady_clock::now() - started < 5s);
  for (const auto id : all) {
    const auto states = log.states(id);
    REQUIRE(!states.empty());
    CHECK(states.back() == "stopped");
  }
  CHECK(distributor.idle());
}

OBSUNIX_TEST(keys_never_reach_events_or_logs) {
  const std::string first_key = "synthetic-secret-alpha-7f3a";
  const std::string second_key = "synthetic-secret-bravo-91cd";
  // Rejections echo the publish name, as some real servers do.
  RtmpTestServer server;
  RtmpTestServer rejecting(ServerMode::RejectPublish);
  REQUIRE(server.ok() && rejecting.ok());
  REQUIRE(!rtmp_backend_problem().has_value());  // initializes GStreamer
  SyntheticDistributor distributor;
  EventLog log;
  LogCapture capture;
  {
    auto adapter = make_rtmp_streaming(distributor, options());
    // Two destinations that differ only by key, live and then reconnecting.
    adapter->start(request(server.port(), kFirst, CanvasId::Horizontal, first_key), log);
    adapter->start(request(server.port(), kSecond, CanvasId::Horizontal, second_key), log);
    adapter->start(request(rejecting.port(), kThird, CanvasId::Horizontal, first_key), log);
    adapter->start(request(rejecting.port(), kFourth, CanvasId::Horizontal, second_key), log);
    CHECK(log.wait_state(kFirst, "live"));
    CHECK(log.wait_state(kSecond, "live"));
    CHECK(log.wait_state(kThird, "failed"));
    CHECK(log.wait_state(kFourth, "failed"));
    server.set_mode(ServerMode::RejectPublish);
    server.drop_connections();
    CHECK(wait_until([&] { return server.snapshot().connections >= 6; }));
    adapter->stop(kFirst);
    adapter->stop(kSecond);
    CHECK(log.wait_state(kFirst, "stopped"));
    CHECK(log.wait_state(kSecond, "stopped"));
  }
  const std::string text = capture.finish();
  CHECK(text.size() > 10000);  // the capture really saw the pipelines
  CHECK(text.find("flvmux") != std::string::npos);
  for (const auto& key : {first_key, second_key}) {
    CHECK(text.find(key) == std::string::npos);
    for (const auto& event : log.snapshot()) {
      if (event.reason) CHECK(event.reason->message.find(key) == std::string::npos);
    }
  }
}
