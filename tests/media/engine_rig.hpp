#pragma once

// The manually driven engine shared by the engine and canvas tests.

#include <cmath>
#include <functional>
#include <memory>
#include <vector>

#include "obsunix/core.hpp"
#include "obsunix/media/engine.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"

namespace obsunix::media::testing {

inline constexpr std::uint32_t kRed = 0xFF0000, kGreen = 0x00FF00, kBlue = 0x0000FF;
inline constexpr SessionId kScreenSession{11}, kCameraSession{12}, kMicSession{13};

// A 320x180 horizontal canvas, so the vertical one is 180x320.
inline MediaConfig test_config() {
  MediaConfig c;
  c.width = 320;
  c.height = 180;
  c.video_bitrate_kbps = 1500;
  c.run_thread = false;  // the test drives the media clock
  c.use_gpu = false;     // the GPU paths have tests of their own
  return c;
}

inline VideoFrame solid(std::uint32_t w, std::uint32_t h, std::uint32_t rgb) {
  return obsunix::testing::make_test_video_frame(w, h, PixelFormat::Bgra8, 0xFF000000u | rgb, MediaTime{});
}

struct Point {
  std::uint32_t x = 0, y = 0;
};

// Middle of the camera inset of the overlay preset on the 320x180 canvas.
inline Point overlay_camera_center(Size camera) {
  const Rect r = plan_canvas({320, 180}, preset_canvas(Layout::ScreenWithCameraOverlay, CanvasId::Horizontal),
                             Size{640, 360}, camera)[1].destination;
  return {r.x + r.width / 2, r.y + r.height / 2};
}

// A manually driven engine plus a 440 Hz microphone that can be muted.
struct Rig {
  obsunix::testing::ManualClock clock;
  PreviewMailbox preview;   // horizontal
  PreviewMailbox vertical;  // vertical
  std::unique_ptr<MediaEngine> engine;
  MediaTime origin{};
  std::uint64_t mic_frames = 0;
  float mic_amplitude = 0.5f;
  bool mic_on = true;

  explicit Rig(MediaConfig cfg = test_config(), bool vertical_preview = true) {
    const MediaTime start = std::chrono::seconds(100);
    clock.set(start);
    auto made = MediaEngine::create(cfg, clock, preview, vertical_preview ? &vertical : nullptr);
    REQUIRE(made.has_value());
    engine = std::move(*made);
    engine->start();
    origin = start;
  }
  ~Rig() { engine->stop(); }

  MediaTime rel() const { return clock.now() - origin; }

  // Advances the media clock by `duration` in 10 ms steps, feeding the mic.
  void run(std::chrono::milliseconds duration, const std::function<void()>& each_step = {}) {
    using std::chrono::milliseconds;
    for (milliseconds t{0}; t < duration; t += milliseconds(10)) {
      if (mic_on) {
        auto s = std::make_shared<std::vector<float>>();
        for (int i = 0; i < 480; ++i) {
          const float v = mic_amplitude * static_cast<float>(std::sin(2 * 3.14159265358979 * 440.0 * double(mic_frames++) / 48000.0));
          s->push_back(v);
          s->push_back(v);
        }
        AudioBlock b;
        b.frame_count = 480;
        b.samples = s;
        engine->on_audio_block(SourceSlot::Microphone, kMicSession, b);
      }
      if (each_step) each_step();
      clock.advance(milliseconds(10));
      engine->advance_to(clock.now());
    }
  }
};

}  // namespace obsunix::media::testing
