#pragma once

// Shared pieces for the integration tests.

#include <cstring>
#include <memory>
#include <vector>

#include "composition.hpp"
#include "fake_backends.hpp"  // tests/screencast: FakePortal, new_remote
#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"

namespace obsunix::app::testing {

using obsunix::screencast::PortalStream;
using obsunix::screencast::StreamFormat;
using obsunix::screencast::StreamListener;
using obsunix::screencast::StreamReceiver;
using obsunix::screencast::StreamReceiverFactory;
using obsunix::screencast::UniqueFd;
using obsunix::screencast::testing::FakePortal;
using obsunix::screencast::testing::new_remote;

// A PipeWire stand-in that can send solid-color frames of a chosen size.
class ColorReceiver final : public StreamReceiver {
 public:
  void connect(UniqueFd remote, std::uint32_t, std::weak_ptr<StreamListener> listener) override {
    remote_ = std::move(remote);
    listener_ = std::move(listener);
  }

  void negotiated(std::uint32_t w = 64, std::uint32_t h = 36) {
    width_ = w;
    height_ = h;
    StreamFormat f;
    f.width = w;
    f.height = h;
    f.pixel_format = PixelFormat::Bgra8;
    listener_.lock()->connected(f);
  }

  // `rgb` is 0xRRGGBB.
  void send_color(std::uint32_t rgb, MediaTime pts = {}) {
    std::vector<std::byte> bytes(std::size_t{width_} * height_ * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 4) {
      bytes[i + 0] = std::byte(rgb & 0xFF);
      bytes[i + 1] = std::byte((rgb >> 8) & 0xFF);
      bytes[i + 2] = std::byte((rgb >> 16) & 0xFF);
      bytes[i + 3] = std::byte(0xFF);
    }
    VideoFrame frame;
    frame.width = width_;
    frame.height = height_;
    frame.format = PixelFormat::Bgra8;
    frame.pts = pts;
    frame.planes[0] = {0, width_ * 4};
    frame.storage = std::make_shared<MemoryFrameStorage>(std::move(bytes));
    listener_.lock()->frame(frame);
  }

 private:
  UniqueFd remote_;
  std::weak_ptr<StreamListener> listener_;
  std::uint32_t width_ = 64, height_ = 36;
};

class ColorReceivers final : public StreamReceiverFactory {
 public:
  std::shared_ptr<StreamReceiver> create() override {
    auto r = std::make_shared<ColorReceiver>();
    made.push_back(r);
    return r;
  }
  ColorReceiver& at(std::size_t i) { return *made.at(i); }
  std::vector<std::shared_ptr<ColorReceiver>> made;
};

inline PortalStream display_stream(std::uint32_t node = 7) {
  PortalStream s;
  s.node_id = node;
  s.kind = ShareKind::Display;
  s.size = {{1920, 1080}};
  return s;
}

// The application with fake portal and stream backends and a manual media clock.
struct App {
  obsunix::testing::ManualClock clock;
  std::shared_ptr<FakePortal> portal = std::make_shared<FakePortal>();
  std::shared_ptr<ColorReceivers> receivers = std::make_shared<ColorReceivers>();
  std::unique_ptr<Composition> composition;
  std::unique_ptr<obsunix::testing::HeadlessClient> client;

  explicit App(CompositionOptions options = {}) {
    options.clock = &clock;
    options.desktop_devices = false;  // never open the real camera or microphone
    options.portal = portal;
    options.receivers = receivers;
    options.media_config.run_thread = false;  // the test drives the media clock
    options.media_config.width = 320;
    options.media_config.height = 180;
    composition = Composition::create(std::move(options));
    client = std::make_unique<obsunix::testing::HeadlessClient>(composition->core());
  }
  ~App() {
    client.reset();
    composition.reset();
  }

  Core& core() { return composition->core(); }
  const Snapshot& state() const { return client->state(); }

  // Runs the whole open flow for the screen slot and returns the receiver.
  // The picker is answered by granting `node`; the stream then negotiates.
  ColorReceiver& open_screen(std::uint32_t node = 7) {
    client->issue(SelectSource{SourceSlot::Screen, std::nullopt});
    int fd = -1;
    portal->grant(portal->last(), {display_stream(node)}, new_remote(&fd));
    auto& receiver = receivers->at(receivers->made.size() - 1);
    receiver.negotiated();
    client->pump();
    return receiver;
  }

  // Advances the media clock and renders what is due.
  void tick(MediaTime by) {
    clock.advance(by);
    if (auto* e = composition->engine()) e->advance_to(clock.now());
  }
};

inline bool is_color(const VideoFrame& f, std::uint32_t x, std::uint32_t y, std::uint32_t rgb,
                     int tolerance = 3) {
  const auto bytes = f.plane_bytes(0);
  const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data()) +
                  static_cast<std::size_t>(y) * f.planes[0].stride + std::size_t{x} * 4;
  auto near = [&](int a, int b) { return a >= b - tolerance && a <= b + tolerance; };
  return near(p[2], (rgb >> 16) & 0xFF) && near(p[1], (rgb >> 8) & 0xFF) && near(p[0], rgb & 0xFF);
}

}  // namespace obsunix::app::testing
