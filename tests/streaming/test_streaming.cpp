#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "flv_decode.hpp"
#include "obsunix/media/engine.hpp"
#include "obsunix/streaming/rtmp_streaming.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"
#include "rtmp_test_server.hpp"

using namespace obsunix;
using namespace obsunix::media;
using namespace obsunix::streaming;
using namespace obsunix::streaming::testing;
using namespace std::chrono_literals;

namespace {

constexpr SessionId kScreen{11}, kMic{13};
constexpr const char* kKey = "synthetic-test-key-0123";

struct EventLog final : StreamEvents {
  struct Event {
    SessionId session;
    std::string state;
    std::optional<Reason> reason;
  };
  std::mutex mu;
  std::condition_variable cv;
  std::vector<Event> events;

  void live(SessionId id) override { push({id, "live", {}}); }
  void stopped(SessionId id) override { push({id, "stopped", {}}); }
  void failed(SessionId id, Reason reason) override { push({id, "failed", std::move(reason)}); }

  void push(Event e) {
    {
      std::lock_guard lock(mu);
      events.push_back(std::move(e));
    }
    cv.notify_all();
  }

  bool wait(std::size_t count, std::chrono::milliseconds timeout = 5s) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, timeout, [&] { return events.size() >= count; });
  }

  std::vector<Event> snapshot() {
    std::lock_guard lock(mu);
    return events;
  }
};

MediaConfig config() {
  MediaConfig c;
  c.width = 320;
  c.height = 180;
  c.video_bitrate_kbps = 1000;
  return c;
}

// The real engine with a synthetic 30 fps screen and a 440 Hz microphone.
struct Rig {
  SteadyClock clock;
  PreviewMailbox preview;
  std::unique_ptr<MediaEngine> engine;
  std::atomic<bool> feeding{true};
  std::thread feeder;

  Rig() {
    auto made = MediaEngine::create(config(), clock, preview);
    REQUIRE(made.has_value());
    engine = std::move(*made);
    REQUIRE(engine->encoder_summary().has_value());
    engine->start();
    engine->activate_source(SourceSlot::Screen, kScreen);
    engine->activate_source(SourceSlot::Microphone, kMic);
    feeder = std::thread([this] {
      std::uint64_t frames = 0;
      auto next = std::chrono::steady_clock::now();
      int tick = 0;
      while (feeding) {
        std::this_thread::sleep_until(next);
        auto s = std::make_shared<std::vector<float>>();
        for (int i = 0; i < 480; ++i) {
          const float v = 0.5f * static_cast<float>(std::sin(2 * 3.14159265358979 * 440.0 * double(frames++) / 48000.0));
          s->push_back(v);
          s->push_back(v);
        }
        AudioBlock b;
        b.pts = clock.now();
        b.frame_count = 480;
        b.samples = s;
        engine->on_audio_block(kMic, b);
        if (tick++ % 3 == 0) {
          engine->on_video_frame(SourceSlot::Screen, kScreen,
                                 obsunix::testing::make_test_video_frame(640, 360, PixelFormat::Bgra8,
                                                                         0xFFFF0000u, clock.now()));
        }
        next += 10ms;
      }
    });
  }
  ~Rig() {
    feeding = false;
    if (feeder.joinable()) feeder.join();
    engine->stop();
  }
};

StreamRequest request(const RtmpTestServer& server, SessionId id = SessionId{1}) {
  return {id, "rtmp://127.0.0.1:" + std::to_string(server.port()) + "/live", kKey};
}

RtmpOptions fast_options() {
  RtmpOptions options;
  options.connect_timeout = 3s;
  options.stall_timeout = 2s;
  options.stop_timeout = 350ms;
  return options;
}

void check_terminal(const EventLog::Event& event, SessionId id, std::string_view state) {
  CHECK(event.session == id);
  CHECK(event.state == state);
}

}  // namespace

OBSUNIX_TEST(publish_requires_acceptance_and_sends_decodable_video_and_audio) {
  REQUIRE(!rtmp_backend_problem().has_value());
  RtmpTestServer server;
  REQUIRE(server.ok());
  Rig rig;
  EventLog log;
  auto adapter = make_rtmp_streaming(*rig.engine, fast_options());
  const auto req = request(server);
  adapter->start(req, log);
  REQUIRE(log.wait(1));
  check_terminal(log.snapshot().front(), req.session, "live");
  REQUIRE(server.wait_for([](const ServerSnapshot& s) { return s.media_messages >= 50; }, 3000));
  adapter->stop(req.session);
  REQUIRE(log.wait(2));
  check_terminal(log.snapshot().back(), req.session, "stopped");
  const auto snap = server.snapshot();
  CHECK(snap.publish_seen);
  CHECK(snap.app == "live");
  CHECK(snap.publish_name == kKey);
  const auto decoded = decode_flv(server.flv());
  REQUIRE(decoded.ok);
  REQUIRE(decoded.pictures.size() >= 8);
  const auto picture = decoded.pictures.front();
  CHECK(picture.width == 320);
  CHECK(picture.height == 180);
  CHECK(picture.r > 180 && picture.g < 40 && picture.b < 40);
  CHECK(decoded.pictures.back().pts_ns > picture.pts_ns);
  CHECK(decoded.sample_rate == 48000);
  CHECK(decoded.audio_rms(0.05, 0.25) > 0.05);
}

OBSUNIX_TEST(rejected_publish_reports_failure_and_allows_manual_retry) {
  RtmpTestServer rejecting(ServerMode::RejectPublish);
  RtmpTestServer receiving;
  REQUIRE(rejecting.ok() && receiving.ok());
  Rig rig;
  EventLog log;
  auto adapter = make_rtmp_streaming(*rig.engine, fast_options());
  const auto first = request(rejecting);
  adapter->start(first, log);
  REQUIRE(log.wait(1));
  const auto failed = log.snapshot().front();
  check_terminal(failed, first.session, "failed");
  REQUIRE(failed.reason.has_value());
  CHECK(failed.reason->message.find(kKey) == std::string::npos);
  CHECK(rejecting.snapshot().publish_seen);
  CHECK(rejecting.snapshot().media_messages == 0);

  const auto second = request(receiving, SessionId{2});
  adapter->start(second, log);
  REQUIRE(log.wait(2));
  check_terminal(log.snapshot().back(), second.session, "live");
  adapter->stop(second.session);
  REQUIRE(log.wait(3));
  check_terminal(log.snapshot().back(), second.session, "stopped");
}

OBSUNIX_TEST(disconnect_during_publish_reports_failure_for_the_live_session) {
  RtmpTestServer server(ServerMode::DropAfterMedia, 35);
  REQUIRE(server.ok());
  Rig rig;
  EventLog log;
  auto adapter = make_rtmp_streaming(*rig.engine, fast_options());
  const auto req = request(server);
  adapter->start(req, log);
  REQUIRE(log.wait(2));
  const auto events = log.snapshot();
  check_terminal(events.front(), req.session, "live");
  check_terminal(events.back(), req.session, "failed");
  REQUIRE(events.back().reason.has_value());
  CHECK(events.back().reason->message.find(kKey) == std::string::npos);
}

OBSUNIX_TEST(stop_while_awaiting_publish_acknowledgement_cancels_the_connection) {
  RtmpTestServer server(ServerMode::SilentPublish);
  REQUIRE(server.ok());
  Rig rig;
  EventLog log;
  auto options = fast_options();
  options.connect_timeout = 9s;
  auto adapter = make_rtmp_streaming(*rig.engine, options);
  const auto req = request(server);
  adapter->start(req, log);
  REQUIRE(server.wait_for([](const ServerSnapshot& s) { return s.publish_seen; }, 2500));
  CHECK(log.snapshot().empty());
  adapter->stop(req.session);
  REQUIRE(log.wait(1, 2s));
  check_terminal(log.snapshot().back(), req.session, "stopped");
  CHECK(server.snapshot().media_messages == 0);
}

OBSUNIX_TEST(unanswered_publish_times_out_without_becoming_live) {
  RtmpTestServer server(ServerMode::SilentPublish);
  REQUIRE(server.ok());
  Rig rig;
  EventLog log;
  auto options = fast_options();
  options.connect_timeout = 900ms;
  auto adapter = make_rtmp_streaming(*rig.engine, options);
  const auto req = request(server);
  adapter->start(req, log);
  REQUIRE(log.wait(1));
  check_terminal(log.snapshot().front(), req.session, "failed");
  CHECK(server.snapshot().publish_seen);
  CHECK(server.snapshot().media_messages == 0);
}

OBSUNIX_TEST(unresponsive_destination_fails_when_the_media_queue_reaches_its_bound) {
  RtmpTestServer server(ServerMode::SilentPublish);
  REQUIRE(server.ok());
  Rig rig;
  EventLog log;
  auto options = fast_options();
  options.connect_timeout = 9s;
  options.max_queued_duration = 150ms;
  auto adapter = make_rtmp_streaming(*rig.engine, options);
  const auto req = request(server);
  adapter->start(req, log);
  REQUIRE(log.wait(1, 2s));
  const auto event = log.snapshot().front();
  check_terminal(event, req.session, "failed");
  REQUIRE(event.reason.has_value());
  CHECK(event.reason->message.find("cannot keep up") != std::string::npos);
  CHECK(server.snapshot().publish_seen);
  CHECK(server.snapshot().media_messages == 0);
}
