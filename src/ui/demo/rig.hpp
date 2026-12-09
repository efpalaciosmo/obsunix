#pragma once

// A running studio around a fake core: the real Core and StudioController with
// scriptable adapters and a synthetic preview. Shared by the screenshot dumper
// and the interactive window so both show exactly what the UI does with real
// core transitions.

#include <chrono>
#include <cmath>
#include <memory>
#include <optional>

#include "controller.hpp"
#include "frame.hpp"
#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "raster.hpp"

namespace obsunix::ui::demo {

using namespace obsunix::testing;

// Animated test card: color bars with a moving marker, BGRA.
inline VideoFrame test_card(std::uint32_t w, std::uint32_t h, double t, MediaTime pts) {
  std::vector<std::byte> data(static_cast<std::size_t>(w) * h * 4);
  static constexpr std::uint32_t bars[] = {0xC0C0C0, 0xC0C000, 0x00C0C0, 0x00C000,
                                           0xC000C0, 0xC00000, 0x0000C0};
  const auto marker = static_cast<std::uint32_t>(std::fmod(t * 0.25, 1.0) * w);
  for (std::uint32_t y = 0; y < h; ++y) {
    for (std::uint32_t x = 0; x < w; ++x) {
      std::uint32_t rgb = bars[x * 7 / w];
      if (y > h * 3 / 4) rgb = 0x202020 + ((x * 255 / w) * 0x010101);
      if (x + 4 > marker && x < marker + 4) rgb = 0xFFFFFF;
      const auto o = (static_cast<std::size_t>(y) * w + x) * 4;
      data[o + 0] = static_cast<std::byte>(rgb & 0xFF);
      data[o + 1] = static_cast<std::byte>((rgb >> 8) & 0xFF);
      data[o + 2] = static_cast<std::byte>((rgb >> 16) & 0xFF);
      data[o + 3] = std::byte{0xFF};
    }
  }
  VideoFrame f;
  f.width = w;
  f.height = h;
  f.format = PixelFormat::Bgra8;
  f.pts = pts;
  f.planes[0] = {0, w * 4};
  f.storage = std::make_shared<MemoryFrameStorage>(std::move(data));
  return f;
}

struct Rig {
  FakeBackends fakes;
  Core core;
  PreviewMailbox mailbox;
  StudioController ctl;
  FixedMetrics fixed;
  std::unique_ptr<Font> font;
  Size size{1280, 800};
  float scale = 1.0f;
  Frame frame;
  std::optional<VideoFrame> preview;

  explicit Rig(StudioHooks hooks = {})
      : core(fakes.adapters(), fakes.clock),
        ctl([this](Command c) { return core.submit(std::move(c)); }, fakes.clock, std::move(hooks)),
        font(Font::open(theme_font())) {
    core.subscribe(ctl);
    fakes.screen.available = {};
    fakes.camera.available = {device(SourceSlot::Camera, "cam:front", "Integrated Camera"),
                              device(SourceSlot::Camera, "cam:usb", "Logitech BRIO")};
    fakes.microphone.available = {device(SourceSlot::Microphone, "mic:usb", "Blue Yeti"),
                                  device(SourceSlot::Microphone, "mic:builtin", "Built-in Audio")};
    pump();
  }

  static const char* theme_font() { return "JetBrainsMono Nerd Font"; }
  const TextMetrics& metrics() const { return font ? static_cast<const TextMetrics&>(*font) : fixed; }

  static SourceDescriptor device(SourceSlot slot, std::string id, std::string label,
                                 ShareKind kind = ShareKind::Unknown) {
    SourceDescriptor d;
    d.slot = slot;
    d.device_id = std::move(id);
    d.label = std::move(label);
    d.share_kind = kind;
    return d;
  }

  void pump() {
    core.pump();
    ctl.settle();
  }

  // Core-side scripting: these go straight to the core as a P7 integration or
  // backend would, not through the UI.
  void open(SourceSlot slot, std::string label, ShareKind kind = ShareKind::Unknown) {
    auto& cap = slot == SourceSlot::Screen ? fakes.screen
                : slot == SourceSlot::Camera ? fakes.camera
                                             : fakes.microphone;
    cap.mode = FakeCapture::Mode::Manual;
    core.submit(SelectSource{slot, slot == SourceSlot::Screen ? std::nullopt
                                                              : std::optional<std::string>("dev")});
    core.pump();
    cap.complete_open(cap.last_session(), device(slot, "dev", std::move(label), kind));
    pump();
  }
  void start_recording(const char* location = "/home/me/Videos") {
    core.submit(SetRecordingLocation{location});
    core.submit(StartRecording{});
    pump();
    fakes.recording.started(fakes.recording.last_session());
    pump();
  }
  void go_live(const char* endpoint = "rtmps://live.example.com/app", const char* key = "demo-key") {
    core.submit(SetDestination{endpoint, key});
    core.submit(StartStreaming{});
    pump();
    fakes.streaming.live(fakes.streaming.last_session());
    pump();
  }
  void advance(std::chrono::seconds s) {
    fakes.clock.advance(s);
    ctl.tick();
  }

  // Newest preview frame, or null.
  const VideoFrame* current_preview() {
    if (auto f = mailbox.take()) preview = std::move(*f);
    return preview ? &*preview : nullptr;
  }
  void feed_preview(double t) {
    mailbox.publish(test_card(640, 360, t, std::chrono::duration_cast<MediaTime>(
                                               std::chrono::duration<double>(t))));
  }

  void layout() {
    const auto view = ctl.view();
    frame = build_frame({view, size, scale, metrics(), ctl.focus(), ctl.hover(), preview.has_value()});
    ctl.set_hits(frame.hits);
  }

  Image paint() {
    layout();
    return render(frame.ops, size, scale, font.get(), preview ? &*preview : nullptr);
  }
};

}  // namespace obsunix::ui::demo
