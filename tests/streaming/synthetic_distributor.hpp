#pragma once

// A distributor that stands in for the media engine with both canvases: short
// H.264 and AAC clips are encoded once and then repeated in real time with
// continuous timestamps. Horizontal video is red 320x180, vertical video is blue
// 180x320 and the audio, shared by both, is a 440 Hz tone. Subscriptions follow
// the engine's delivery rules because the engine's packet router does them.

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/media/packet_router.hpp"

namespace obsunix::streaming::testing {

class SyntheticDistributor final : public PacketDistributor {
 public:
  // `vertical_padding` adds that many bytes of H.264 filler to every vertical
  // frame, for tests that need a destination whose socket fills up.
  explicit SyntheticDistributor(std::size_t vertical_padding = 0);
  ~SyntheticDistributor() override;

  bool ok() const { return ok_; }

  void attach(OutputKind output, PacketSink& sink) override { router_.attach(output, sink); }
  void detach(OutputKind output) override { router_.detach(output); }
  void subscribe(CanvasId canvas, PacketSink& sink) override;
  void unsubscribe(PacketSink& sink) override;

  // Subscriptions ever made to a canvas, and sinks subscribed right now.
  int subscriptions(CanvasId canvas) const { return made_[canvas_index(canvas)].load(); }
  bool idle() const { return !router_.has_outputs(); }

 private:
  struct Clip {
    EncodedPacket config;
    std::vector<EncodedPacket> packets;
  };
  void feed();

  media::PacketRouter router_{8u * 1024 * 1024, {}};
  std::array<Clip, 2> video_;
  Clip audio_;
  std::array<std::atomic<int>, 2> made_{};
  bool ok_ = false;
  std::atomic<bool> feeding_{true};
  std::thread feeder_;
};

}  // namespace obsunix::streaming::testing
