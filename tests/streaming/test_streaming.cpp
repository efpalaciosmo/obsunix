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
  std::mutex mu;
  std::condition_variable cv;
  std::vector<std::string> events;
  std::vector<Reason> reasons;
  void live(SessionId) override { push("live"); }
  void stopped(SessionId) override { push("stopped"); }
  void failed(SessionId, Reason r) override { { std::lock_guard l(mu); reasons.push_back(r); } push("failed"); }
  void push(std::string e) { { std::lock_guard l(mu); events.push_back(std::move(e)); } cv.notify_all(); }
  bool wait(const std::string& e, std::chrono::milliseconds t = 10s) {
    std::unique_lock l(mu);
    return cv.wait_for(l, t, [&] { return std::find(events.begin(), events.end(), e) != events.end(); });
  }
  std::vector<std::string> all() { std::lock_guard l(mu); return events; }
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
  std::atomic<std::uint32_t> color{0xFF0000};

  Rig() {
    auto made = MediaEngine::create(config(), clock, preview);
    REQUIRE(made.has_value());
    engine = std::move(*made);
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
        b.frame_count = 480;
        b.samples = s;
        engine->on_audio_block(kMic, b);
        if (tick++ % 3 == 0) {
          engine->on_video_frame(SourceSlot::Screen, kScreen,
                                 obsunix::testing::make_test_video_frame(640, 360, PixelFormat::Bgra8,
                                                                         0xFF000000u | color.load(), MediaTime{}));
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

StreamRequest request(const RtmpTestServer& server, const char* path = "live") {
  return {SessionId{1}, "rtmp://127.0.0.1:" + std::to_string(server.port()) + "/" + path, kKey};
}

}  // namespace

OBSUNIX_TEST(experiment_accept) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  RtmpTestServer server;
  REQUIRE(server.ok());
  Rig rig;
  EventLog log;
  auto adapter = make_rtmp_streaming(*rig.engine);
  adapter->start(request(server), log);
  std::this_thread::sleep_for(4s);
  adapter->stop(SessionId{1});
  CHECK(log.wait("stopped"));
  auto snap = server.snapshot();
  std::printf("events:");
  for (auto& e : log.all()) std::printf(" %s", e.c_str());
  std::printf("\ncmds:");
  for (auto& c : snap.commands) std::printf(" %s", c.c_str());
  std::printf("\napp=%s media=%zu delete=%d\n", snap.app.c_str(), snap.media_messages, snap.delete_stream_seen);
  const auto dec = decode_flv(server.flv());
  std::printf("decode ok=%d pictures=%zu samples=%zu rate=%u\n", dec.ok, dec.pictures.size(), dec.samples.size(), dec.sample_rate);
  if (!dec.pictures.empty()) std::printf("pic0 %ux%u rgb=%d,%d,%d\n", dec.pictures[0].width, dec.pictures[0].height, dec.pictures[0].r, dec.pictures[0].g, dec.pictures[0].b);
}
