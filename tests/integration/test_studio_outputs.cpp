// The round 3 flow through the assembled application: two prepared scenes,
// switched while recording and broadcasting to two horizontal destinations and
// a vertical one, then one destination cut. Synthetic screen and camera, the
// real engine and outputs, loopback RTMP servers.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <thread>

#include "flv_decode.hpp"
#include "media_probe.hpp"
#include "obsunix/recording/recording.hpp"
#include "obsunix/streaming/rtmp_streaming.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "rig.hpp"
#include "rtmp_test_server.hpp"

using namespace obsunix;
using namespace obsunix::app;
using namespace obsunix::app::testing;
using namespace std::chrono_literals;
using recording::testing::probe_file;
using streaming::testing::decode_flv;
using streaming::testing::RtmpTestServer;

namespace {

constexpr std::uint32_t kScreenColor = 0x3060C0;  // blue
constexpr std::uint32_t kCameraColor = 0x20C040;  // green

// A camera that opens at once and delivers a picture when the test asks.
class ColorCamera final : public CaptureAdapter {
 public:
  explicit ColorCamera(VideoSink& sink) : sink_(sink) {}
  std::vector<SourceDescriptor> list_sources(SourceSlot) override { return {}; }
  void open(const OpenRequest& request, CaptureEvents& events) override {
    session = request.session;
    SourceDescriptor descriptor;
    descriptor.slot = SourceSlot::Camera;
    descriptor.device_id = "synthetic";
    events.opened(request.session, descriptor);
  }
  void close(SessionId) override {}

  void send(std::uint32_t rgb, MediaTime pts) {
    std::vector<std::byte> bytes(64u * 36u * 4u);
    for (std::size_t i = 0; i < bytes.size(); i += 4) {
      bytes[i] = std::byte(rgb & 0xFF);
      bytes[i + 1] = std::byte((rgb >> 8) & 0xFF);
      bytes[i + 2] = std::byte((rgb >> 16) & 0xFF);
      bytes[i + 3] = std::byte{0xFF};
    }
    VideoFrame frame;
    frame.width = 64;
    frame.height = 36;
    frame.pts = pts;
    frame.planes[0] = {0, 64 * 4};
    frame.storage = std::make_shared<MemoryFrameStorage>(std::move(bytes));
    sink_.on_video_frame(SourceSlot::Camera, session, frame);
  }

  SessionId session;

 private:
  VideoSink& sink_;
};

struct Folder {
  Folder() {
    auto name = (std::filesystem::temp_directory_path() / "obsunix-studio-XXXXXX").string();
    if (const auto* created = ::mkdtemp(name.data())) path = created;
  }
  ~Folder() {
    std::error_code error;
    if (!path.empty()) std::filesystem::remove_all(path, error);
  }
  std::filesystem::path path;
};

// Advances the media clock in real time until `condition` holds.
bool pump_until(App& app, auto condition) {
  auto tick = std::chrono::steady_clock::now();
  const auto end = tick + 10s;
  do {
    app.tick(10ms);
    app.client->pump();
    if (condition()) return true;
    tick += 10ms;
    std::this_thread::sleep_until(tick);
  } while (std::chrono::steady_clock::now() < end);
  return false;
}

void run_for(App& app, std::chrono::milliseconds duration) {
  const auto start = app.clock.now();
  pump_until(app, [&] { return app.clock.now() - start >= duration; });
}

template <class Picture>
bool is_blue(const Picture& p) { return p.b > p.r + 60 && p.b > p.g + 40; }
template <class Picture>
bool is_green(const Picture& p) { return p.g > p.r + 60 && p.g > p.b + 40; }

}  // namespace

OBSUNIX_TEST(scenes_switch_on_air_and_one_cut_destination_reconnects_alone) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  RtmpTestServer wide_a, wide_b, tall;
  REQUIRE(wide_a.ok());
  REQUIRE(wide_b.ok());
  REQUIRE(tall.ok());

  ColorCamera* camera = nullptr;
  CompositionOptions options;
  if (const char* encoder = std::getenv("OBSUNIX_TEST_VIDEO_ENCODER")) {
    options.media_config.video_encoder = encoder;
  }
  options.make_camera = [&](VideoSink& video, AudioSink&) {
    auto made = std::make_unique<ColorCamera>(video);
    camera = made.get();
    return made;
  };
  options.make_recording = [](PacketDistributor& d) { return recording::make_recording(d); };
  options.make_streaming = [](PacketDistributor& d) {
    streaming::RtmpOptions rtmp;
    rtmp.reconnect_initial_delay = 300ms;
    return streaming::make_rtmp_streaming(d, rtmp);
  };
  App app(std::move(options));
  REQUIRE(app.composition->engine()->encoder_summary().has_value());

  auto& screen = app.open_screen();
  app.client->issue(SelectSource{SourceSlot::Camera, std::string("synthetic")});
  REQUIRE(pump_until(app, [&] {
    return app.state().source(SourceSlot::Camera).status == SourceStatus::Active;
  }));
  REQUIRE(camera != nullptr);
  screen.send_color(kScreenColor);
  camera->send(kCameraColor, app.clock.now());

  // "Empezamos pronto": camera only. "En directo": screen with the camera inset
  // on horizontal, camera filling the vertical canvas.
  const auto soon = app.state().scene.active;
  app.client->issue(RenameScene{soon, "Empezamos pronto"});
  app.client->issue(SetLayout{Layout::CameraOnly});
  app.client->issue(CreateScene{"En directo"});
  const auto live = app.state().scene.active;
  app.client->issue(SetLayout{Layout::ScreenWithCameraOverlay});
  app.client->issue(SetLayer{live, CanvasId::Vertical, SourceSlot::Camera, {}, true});
  app.client->issue(SelectScene{soon});

  app.client->issue(SetRecordingLocation{folder.path});
  app.client->issue(StartRecording{});
  const auto add = [&](const char* name, const RtmpTestServer& server, CanvasId canvas) {
    app.client->issue(AddDestination{
        name, "rtmp://127.0.0.1:" + std::to_string(server.port()) + "/live",
        std::string("synthetic-") + name, canvas});
  };
  add("wide-a", wide_a, CanvasId::Horizontal);
  add("wide-b", wide_b, CanvasId::Horizontal);
  add("tall", tall, CanvasId::Vertical);
  app.client->issue(StartBroadcast{});

  const auto phase = [&](std::size_t i) { return app.state().destinations.at(i).phase; };
  REQUIRE(pump_until(app, [&] {
    return app.state().recording.phase == RecordingPhase::Recording &&
           phase(0) == StreamPhase::Live && phase(1) == StreamPhase::Live &&
           phase(2) == StreamPhase::Live;
  }));
  run_for(app, 1s);
  app.client->issue(SelectScene{live});
  run_for(app, 1s);

  const auto session_a = app.state().destinations.at(0).session;
  const auto session_tall = app.state().destinations.at(2).session;
  const auto before_a = wide_a.snapshot().media_messages;
  const auto before_tall = tall.snapshot().media_messages;
  wide_b.drop_connections();
  REQUIRE(pump_until(app, [&] { return phase(1) == StreamPhase::Reconnecting; }));
  CHECK_EQ(phase(0), StreamPhase::Live);
  CHECK_EQ(phase(2), StreamPhase::Live);
  CHECK_EQ(app.state().recording.phase, RecordingPhase::Recording);
  REQUIRE(pump_until(app, [&] { return phase(1) == StreamPhase::Live; }));
  run_for(app, 1s);

  CHECK(app.state().broadcasting);
  CHECK_EQ(wide_a.snapshot().connections, 1);
  CHECK_EQ(wide_b.snapshot().connections, 2);
  CHECK_EQ(tall.snapshot().connections, 1);
  CHECK_EQ(app.state().destinations.at(0).session, session_a);
  CHECK_EQ(app.state().destinations.at(2).session, session_tall);
  CHECK(wide_a.snapshot().media_messages > before_a + 30);
  CHECK(tall.snapshot().media_messages > before_tall + 30);

  // Back to the first scene: the recording shows it, so it outlived the cut.
  app.client->issue(SelectScene{soon});
  run_for(app, 1s);
  app.client->issue(StopRecording{});
  app.client->issue(StopBroadcast{});
  REQUIRE(pump_until(app, [&] {
    return app.state().recording.phase == RecordingPhase::Saved && app.state().outputs_idle();
  }));

  const auto file = probe_file(*app.state().recording.saved_path);
  REQUIRE(file.opened);
  REQUIRE(file.frames.size() >= 60);
  CHECK(file.width > file.height);
  CHECK(is_green(file.frames.front()));
  CHECK(std::any_of(file.frames.begin(), file.frames.end(),
                    [](const auto& f) { return is_blue(f); }));
  CHECK(is_green(file.frames.back()));

  const auto reconnected = decode_flv(wide_b.flv(2));
  REQUIRE(!reconnected.pictures.empty());
  CHECK(reconnected.pictures.front().width > reconnected.pictures.front().height);
  CHECK(is_blue(reconnected.pictures.front()));

  // The vertical output shows the camera in both scenes; while the horizontal
  // ones showed the screen it never turned blue.
  const auto vertical = decode_flv(tall.flv());
  REQUIRE(!vertical.pictures.empty());
  CHECK(vertical.pictures.front().height > vertical.pictures.front().width);
  CHECK(std::all_of(vertical.pictures.begin(), vertical.pictures.end(),
                    [](const auto& p) { return is_green(p); }));
}

OBSUNIX_TEST(chosen_resolution_and_frame_rate_reach_the_recording_and_the_stream) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  RtmpTestServer server;
  REQUIRE(server.ok());

  CompositionOptions options;
  if (const char* encoder = std::getenv("OBSUNIX_TEST_VIDEO_ENCODER")) {
    options.media_config.video_encoder = encoder;
  }
  options.make_recording = [](PacketDistributor& d) { return recording::make_recording(d); };
  options.make_streaming = [](PacketDistributor& d) {
    return streaming::make_rtmp_streaming(d, streaming::RtmpOptions{});
  };
  App app(std::move(options));
  auto& screen = app.open_screen();
  screen.send_color(kScreenColor);

  app.client->issue(SetVideoSettings{VideoSettings{Resolution::P480, 60, 2500}});
  app.client->issue(SetRecordingLocation{folder.path});
  app.client->issue(StartRecording{});
  app.client->issue(AddDestination{
      "local", "rtmp://127.0.0.1:" + std::to_string(server.port()) + "/live", "synthetic-key",
      CanvasId::Horizontal});
  app.client->issue(StartBroadcast{});
  REQUIRE(pump_until(app, [&] {
    return app.state().recording.phase == RecordingPhase::Recording &&
           app.state().destinations.at(0).phase == StreamPhase::Live;
  }));
  run_for(app, 2s);
  app.client->issue(StopRecording{});
  app.client->issue(StopBroadcast{});
  REQUIRE(pump_until(app, [&] {
    return app.state().recording.phase == RecordingPhase::Saved && app.state().outputs_idle();
  }));

  const auto file = probe_file(*app.state().recording.saved_path);
  REQUIRE(file.opened);
  CHECK_EQ(file.width, 854);
  CHECK_EQ(file.height, 480);
  REQUIRE(file.frames.size() >= 60);
  const double rate = static_cast<double>(file.frames.size() - 1) /
                      (file.frames.back().pts_s - file.frames.front().pts_s);
  CHECK(rate > 55 && rate < 65);
  CHECK(is_blue(file.frames.back()));

  const auto stream = decode_flv(server.flv());
  REQUIRE(!stream.pictures.empty());
  CHECK_EQ(stream.pictures.front().width, 854u);
  CHECK_EQ(stream.pictures.front().height, 480u);
}
