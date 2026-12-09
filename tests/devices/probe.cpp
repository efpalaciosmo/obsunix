// Manual host check for packet P2 (not a registered test).
//
//   obsunix-devices-probe mic [seconds]      list microphones, open one, show its level
//   obsunix-devices-probe camera [seconds]   list cameras, open one (the desktop may ask
//                                            for permission), count frames
//   obsunix-devices-probe mic <device id>    open that device instead of the default
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "obsunix/devices/devices.hpp"

using namespace obsunix;

namespace {

struct Counting final : VideoSink, AudioSink {
  void on_video_frame(SourceSlot, SessionId, const VideoFrame& f) override {
    std::lock_guard l(mu);
    ++frames;
    width = f.width;
    height = f.height;
    if (!first_alpha) {
      first_alpha = true;
      alpha = static_cast<int>(f.storage->bytes()[3]);
    }
  }
  void on_audio_block(SessionId, const AudioBlock& b) override {
    std::lock_guard l(mu);
    ++blocks;
    audio_frames += b.frame_count;
  }
  std::mutex mu;
  int frames = 0, blocks = 0;
  std::uint64_t audio_frames = 0;
  std::uint32_t width = 0, height = 0;
  bool first_alpha = false;
  int alpha = -1;
};

struct Events final : CaptureEvents {
  void opened(SessionId, SourceDescriptor d) override {
    std::printf("opened: %s (id %s)\n", d.label.c_str(), d.device_id.c_str());
    std::lock_guard l(mu);
    state = 1;
  }
  void cancelled(SessionId) override {
    std::puts("cancelled");
    std::lock_guard l(mu);
    state = 2;
  }
  void failed(SessionId, Reason r) override {
    std::printf("failed: %s (%s)\n", r.message.c_str(), std::string(to_string(r.kind)).c_str());
    std::lock_guard l(mu);
    state = 2;
  }
  void lost(SessionId, Reason r) override {
    std::printf("lost: %s\n", r.message.c_str());
    std::lock_guard l(mu);
    state = 2;
  }
  int get() { std::lock_guard l(mu); return state; }
  std::mutex mu;
  int state = 0;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || (std::strcmp(argv[1], "mic") && std::strcmp(argv[1], "camera"))) {
    std::puts("usage: obsunix-devices-probe mic|camera [seconds | device id]");
    return 2;
  }
  const bool camera = !std::strcmp(argv[1], "camera");
  int seconds = 4;
  std::string device = devices::kDefaultDevice;
  if (argc > 2) {
    if (std::atoi(argv[2]) > 0) seconds = std::atoi(argv[2]);
    else device = argv[2];
  }

  const auto support = devices::backend_support();
  std::printf("built with pipewire=%d portal=%d\n", support.pipewire, support.portal);
  SteadyClock clock;
  Counting sink;
  const SourceSlot slot = camera ? SourceSlot::Camera : SourceSlot::Microphone;
  auto adapter = camera ? devices::make_desktop_camera_adapter(sink, clock)
                        : devices::make_desktop_microphone_adapter(sink, clock);

  for (const auto& d : adapter->list_sources(slot)) {
    std::printf("  device: %-60s %s\n", d.device_id.c_str(), d.label.c_str());
  }
  if (camera) std::puts("opening the camera (the desktop may ask for permission)...");
  Events events;
  adapter->open(OpenRequest{slot, SessionId{1}, device}, events);

  for (int i = 0; i < 300 && events.get() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  if (events.get() == 1) {
    for (int i = 0; i < seconds * 5 && events.get() == 1; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      if (!camera) {
        const float level = adapter->level().value_or(-1.0f);
        std::printf("\r  level %5.2f |", level);
        for (int k = 0; k < 40; ++k) std::putchar(k < level * 40 ? '#' : ' ');
        std::fflush(stdout);
      }
    }
    std::puts("");
    std::lock_guard l(sink.mu);
    if (camera) {
      std::printf("frames in %d s: %d (%ux%u, first pixel alpha %d)\n", seconds, sink.frames,
                  sink.width, sink.height, sink.alpha);
    } else {
      std::printf("audio in %d s: %d blocks, %llu frames (%.1f kHz effective)\n", seconds,
                  sink.blocks, static_cast<unsigned long long>(sink.audio_frames),
                  static_cast<double>(sink.audio_frames) / seconds / 1000.0);
    }
  }
  adapter->close(SessionId{1});
  std::puts("closed");
  return 0;
}
