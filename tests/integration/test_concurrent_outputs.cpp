#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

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
using streaming::testing::RtmpTestServer;
using streaming::testing::ServerMode;

namespace {

struct ScratchFolder {
  ScratchFolder() {
    auto name = (std::filesystem::temp_directory_path() / "obsunix-outputs-XXXXXX").string();
    if (const auto* created = ::mkdtemp(name.data())) path = created;
  }
  ~ScratchFolder() {
    if (!path.empty()) {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  }
  std::filesystem::path path;
};

CompositionOptions output_options() {
  CompositionOptions options;
  if (const char* encoder = std::getenv("OBSUNIX_TEST_VIDEO_ENCODER")) {
    options.media_config.video_encoder = encoder;
  }
  options.make_recording = [](PacketDistributor& distributor) {
    return recording::make_recording(distributor);
  };
  options.make_streaming = [](PacketDistributor& distributor) {
    return streaming::make_rtmp_streaming(distributor);
  };
  return options;
}

void start_stream(App& app, const RtmpTestServer& server) {
  app.client->issue(AddDestination{
      "main", "rtmp://127.0.0.1:" + std::to_string(server.port()) + "/live", "synthetic-fixture"});
  app.client->issue(StartBroadcast{});
}

bool pump_until(App& app, auto condition) {
  auto tick = std::chrono::steady_clock::now();
  const auto end = tick + 8s;
  do {
    app.tick(10ms);
    app.client->pump();
    if (condition()) return true;
    tick += 10ms;
    std::this_thread::sleep_until(tick);
  } while (std::chrono::steady_clock::now() < end);
  return false;
}

}  // namespace

OBSUNIX_TEST(recording_stays_playable_after_the_live_connection_drops) {
  ScratchFolder folder;
  REQUIRE(!folder.path.empty());
  RtmpTestServer server(ServerMode::DropAfterMedia, 45);
  REQUIRE(server.ok());
  App app(output_options());
  REQUIRE(app.composition->engine()->encoder_summary().has_value());
  auto& receiver = app.open_screen();
  receiver.send_color(0x3060C0);

  app.client->issue(SetRecordingLocation{folder.path});
  app.client->issue(StartRecording{});
  REQUIRE(pump_until(app, [&] { return app.state().recording.phase == RecordingPhase::Recording; }));
  start_stream(app, server);
  REQUIRE(pump_until(app, [&] { return app.state().destinations.at(0).phase == StreamPhase::Live; }));
  REQUIRE(pump_until(app, [&] { return app.state().destinations.at(0).phase == StreamPhase::Reconnecting; }));
  REQUIRE(server.snapshot().media_messages >= 45);
  CHECK_EQ(app.state().recording.phase, RecordingPhase::Recording);

  // A color change proves the file contains frames from after the drop.
  receiver.send_color(0xB02040, app.clock.now());
  const auto resume = app.clock.now();
  REQUIRE(pump_until(app, [&] { return app.clock.now() - resume >= 1s; }));
  app.client->issue(StopRecording{});
  REQUIRE(pump_until(app, [&] { return app.state().recording.phase == RecordingPhase::Saved; }));
  REQUIRE(app.state().recording.saved_path.has_value());
  const auto saved = probe_file(*app.state().recording.saved_path);
  REQUIRE(saved.opened);
  REQUIRE(saved.frames.size() >= 30);
  CHECK(saved.frames.front().b > saved.frames.front().r);
  CHECK(saved.frames.back().r > saved.frames.back().b);
  CHECK(saved.audio_seconds >= 1.0);
}

OBSUNIX_TEST(streaming_keeps_sending_after_an_invalid_recording_location_fails) {
  ScratchFolder folder;
  REQUIRE(!folder.path.empty());
  const auto regular_file = folder.path / "regular-file";
  std::ofstream(regular_file).put('x');

  RtmpTestServer server;
  REQUIRE(server.ok());
  App app(output_options());
  REQUIRE(app.composition->engine()->encoder_summary().has_value());
  app.open_screen().send_color(0x3060C0);
  start_stream(app, server);
  REQUIRE(pump_until(app, [&] { return app.state().destinations.at(0).phase == StreamPhase::Live; }));

  app.client->issue(SetRecordingLocation{regular_file / "cannot-create"});
  app.client->issue(StartRecording{});
  REQUIRE(pump_until(app, [&] { return app.state().recording.phase == RecordingPhase::Failed; }));
  const auto before = server.snapshot().media_messages;
  REQUIRE(pump_until(app, [&] { return server.snapshot().media_messages >= before + 20; }));
  CHECK_EQ(app.state().destinations.at(0).phase, StreamPhase::Live);
  app.client->issue(StopBroadcast{});
  REQUIRE(pump_until(app, [&] { return app.state().destinations.at(0).phase == StreamPhase::Idle; }));
}
