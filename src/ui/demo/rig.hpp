#pragma once

// A running studio around a fake core: the real Core and StudioController with
// scriptable adapters and a synthetic preview. Shared by the screenshot dumper
// and the interactive window so both show exactly what the UI does with real
// core transitions.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>

#include "controller.hpp"
#include "frame.hpp"
#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fake_accounts.hpp"
#include "obsunix/testing/fakes.hpp"
#include "raster.hpp"
#include "theme.hpp"
#ifdef OBSUNIX_DEMO_OVERLAYS
#include "obsunix/media/overlay_raster.hpp"
#endif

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

// Stand-in for the media engine: composes one canvas of the active scene from a
// synthetic screen (16:9 test card) and camera (4:3 figure), each fitted inside
// its layer box and clipped to the canvas, as the core describes layers.
inline VideoFrame compose_canvas(const Snapshot& snap, CanvasId canvas, double t, MediaTime pts) {
  const auto size = canvas_size(canvas);
  const std::uint32_t w = size.width / 2, h = size.height / 2;
  std::vector<std::byte> data(static_cast<std::size_t>(w) * h * 4);
  for (std::size_t i = 3; i < data.size(); i += 4) data[i] = std::byte{0xFF};
  const auto put = [&](std::uint32_t x, std::uint32_t y, std::uint32_t color) {
    const auto o = (static_cast<std::size_t>(y) * w + x) * 4;
    data[o + 0] = static_cast<std::byte>(color & 0xFF);
    data[o + 1] = static_cast<std::byte>((color >> 8) & 0xFF);
    data[o + 2] = static_cast<std::byte>((color >> 16) & 0xFF);
  };
  const VideoFrame screen = test_card(320, 180, t, pts);
  const auto screen_pixel = [&](float u, float v) {
    const auto x = std::min<std::uint32_t>(319, static_cast<std::uint32_t>(u * 320));
    const auto y = std::min<std::uint32_t>(179, static_cast<std::uint32_t>(v * 180));
    const auto* p = screen.storage->bytes().data() + (static_cast<std::size_t>(y) * 320 + x) * 4;
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16);
  };
  const auto camera_pixel = [](float u, float v) -> std::uint32_t {
    const float head = std::hypot((u - 0.5f) * 1.333f, v - 0.4f);
    const float body = std::hypot((u - 0.5f) * 1.333f * 0.7f, v - 1.05f);
    if (head < 0.2f) return 0xE0B090;
    if (body < 0.42f) return 0x3A4A6A;
    return 0x5E5C64;
  };
  const Scene* scene = snap.scene.active_scene();
  if (scene) {
    for (const auto& layer : scene->canvas(canvas).layers) {
      if (!layer.visible || snap.source(layer.slot).status != SourceStatus::Active) continue;
      const float aspect = layer.slot == SourceSlot::Screen ? 16.0f / 9.0f : 4.0f / 3.0f;
      const float bw = layer.rect.width * static_cast<float>(w);
      const float bh = layer.rect.height * static_cast<float>(h);
      const float fw = std::min(bw, bh * aspect), fh = fw / aspect;
      const float fx = layer.rect.x * static_cast<float>(w) + (bw - fw) / 2;
      const float fy = layer.rect.y * static_cast<float>(h) + (bh - fh) / 2;
      const int x0 = std::max(0, static_cast<int>(std::lround(fx)));
      const int y0 = std::max(0, static_cast<int>(std::lround(fy)));
      const int x1 = std::min(static_cast<int>(w), static_cast<int>(std::lround(fx + fw)));
      const int y1 = std::min(static_cast<int>(h), static_cast<int>(std::lround(fy + fh)));
      for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
          const float u = std::clamp((static_cast<float>(x) + 0.5f - fx) / fw, 0.0f, 1.0f);
          const float v = std::clamp((static_cast<float>(y) + 0.5f - fy) / fh, 0.0f, 1.0f);
          put(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
              layer.slot == SourceSlot::Screen ? screen_pixel(u, v) : camera_pixel(u, v));
        }
      }
    }
#ifdef OBSUNIX_DEMO_OVERLAYS
    static const auto rasterizer = media::make_overlay_rasterizer();
    std::vector<media::Placement> plan;
    for (const auto& o : scene->overlays) {
      const auto& box = o.box(canvas);
      if (!box.visible) continue;
      if (const auto picture = rasterizer->render(o, media::box_size({w, h}, box.rect))) {
        media::place_overlay(plan, {w, h}, box.rect, *picture);
      }
    }
    for (const auto& p : plan) {
      const auto pixels = p.overlay->bytes();
      for (std::uint32_t y = 0; y < p.destination.height; ++y) {
        for (std::uint32_t x = 0; x < p.destination.width; ++x) {
          const int cx = p.destination.x + static_cast<int>(x);
          const int cy = p.destination.y + static_cast<int>(y);
          if (cx < 0 || cy < 0 || cx >= static_cast<int>(w) || cy >= static_cast<int>(h)) continue;
          const auto* in = pixels.data() + (std::size_t{y} * p.destination.width + x) * 4;
          auto* out = data.data() + (static_cast<std::size_t>(cy) * w + static_cast<std::size_t>(cx)) * 4;
          const unsigned keep = 255u - std::to_integer<unsigned>(in[3]);
          for (int c = 0; c < 3; ++c) {
            out[c] = static_cast<std::byte>(std::min(
                255u, std::to_integer<unsigned>(in[c]) + std::to_integer<unsigned>(out[c]) * keep / 255u));
          }
        }
      }
    }
#endif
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
  FakeAccounts accounts;  // before the controller, which reads it
  FakeBackends fakes;
  Core core;
  PreviewMailbox mailbox;
  PreviewMailbox vertical_mailbox;
  StudioController ctl;
  FixedMetrics fixed;
  std::unique_ptr<Font> font;
  Size size{1280, 800};
  float scale = 1.0f;
  theme::Palette palette = theme::kDefault;
  Frame frame;
  std::optional<VideoFrame> preview;
  std::optional<VideoFrame> vertical;

  StudioHooks with_accounts(StudioHooks hooks) {
    hooks.accounts = &accounts;
    hooks.open_uri = [](const std::string&) {};
    return hooks;
  }

  explicit Rig(StudioHooks hooks = {})
      : core(fakes.adapters(), fakes.clock),
        ctl([this](Command c) { return core.submit(std::move(c)); }, fakes.clock,
            with_accounts(std::move(hooks))),
        font(Font::open(theme::kFontFamily)) {
    core.subscribe(ctl);
    fakes.screen.available = {};
    fakes.camera.available = {device(SourceSlot::Camera, "cam:front", "Integrated Camera"),
                              device(SourceSlot::Camera, "cam:usb", "Logitech BRIO")};
    fakes.microphone.available = {device(SourceSlot::Microphone, "mic:usb", "Blue Yeti"),
                                  device(SourceSlot::Microphone, "mic:builtin", "Built-in Audio")};
    fakes.system_audio.available = {
        device(SourceSlot::SystemAudio, "default", "Default output")};
    pump();
  }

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
    auto& cap = slot == SourceSlot::Screen        ? fakes.screen
                : slot == SourceSlot::Camera      ? fakes.camera
                : slot == SourceSlot::SystemAudio ? fakes.system_audio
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
  DestinationId add_destination(const char* name, const char* endpoint = "rtmps://live.example.com/app",
                                CanvasId canvas = CanvasId::Horizontal, const char* key = "demo-key") {
    core.submit(AddDestination{name, endpoint, key, canvas});
    pump();
    return ctl.snapshot().destinations.back().id;
  }
  SessionId session_of(DestinationId id) const { return ctl.snapshot().destination(id)->session; }
  // One destination, broadcasting and accepted.
  void go_live() {
    const auto id = add_destination("Twitch");
    core.submit(StartBroadcast{});
    pump();
    fakes.streaming.live(session_of(id));
    pump();
  }
  void advance(std::chrono::seconds s) {
    fakes.clock.advance(s);
    ctl.tick();
  }

  // Newest preview frames, or null.
  const VideoFrame* current_preview() {
    if (auto f = mailbox.take()) preview = std::move(*f);
    if (auto f = vertical_mailbox.take()) vertical = std::move(*f);
    return preview ? &*preview : nullptr;
  }
  void feed_preview(double t) {
    const auto pts = std::chrono::duration_cast<MediaTime>(std::chrono::duration<double>(t));
    mailbox.publish(compose_canvas(ctl.snapshot(), CanvasId::Horizontal, t, pts));
    vertical_mailbox.publish(compose_canvas(ctl.snapshot(), CanvasId::Vertical, t, pts));
  }

  void layout() {
    const auto view = ctl.view();
    frame = build_frame({view, size, scale, metrics(), ctl.focus(), ctl.hover(), preview.has_value(),
                         vertical.has_value(), false, palette});
    ctl.set_hits(frame.hits, size);
  }

  // Click a control of the frame as it stands.
  void click(ControlId id) {
    layout();
    for (const auto& h : frame.hits) {
      if (h.id == id) {
        ctl.pointer_press(h.rect.x + h.rect.w / 2, h.rect.y + h.rect.h / 2);
        ctl.pointer_release(h.rect.x + h.rect.w / 2, h.rect.y + h.rect.h / 2);
        break;
      }
    }
    pump();
  }

  Image paint() {
    layout();
    return render(frame.ops, size, scale, font.get(), preview ? &*preview : nullptr,
                  vertical ? &*vertical : nullptr);
  }
};

}  // namespace obsunix::ui::demo
