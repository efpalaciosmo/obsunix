#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"

namespace obsunix::media {

struct OutputStats {
  bool attached = false;
  bool started = false;            // has been given its first video keyframe
  std::uint64_t delivered_packets = 0;
  std::uint64_t dropped_packets = 0;  // discarded because the sink fell behind
  std::uint64_t resyncs = 0;          // times the channel restarted at a keyframe
  std::size_t queued_bytes = 0;
};

// The packet side of the media engine: routes encoded packets to the attached
// recording and streaming outputs and to the per-canvas subscribers.
//
// Attach rules (contracts.md "Encoded packets", "Output isolation"):
//   * A newly attached sink first receives the codec configuration packets
//     (video, then audio), then media starting at a video keyframe. Audio older
//     than that keyframe is not delivered, so the first timestamp of both
//     tracks is not before the keyframe's.
//   * Each output has its own bounded queue and delivery thread. A sink that
//     does not keep up has its queue discarded and resumes at the next keyframe;
//     it never delays the other output or the encoder.
//   * detach() returns only after the sink's last callback, and never calls the
//     sink again.
// Timestamps are not modified; outputs rebase them.
class PacketRouter final : public PacketDistributor {
 public:
  struct Hooks {
    // An output is waiting for a keyframe of `canvas`; ask that canvas's
    // encoder for one. Called from the attaching or publishing thread.
    std::function<void(CanvasId canvas)> keyframe_wanted;
  };

  PacketRouter(std::size_t queue_limit_bytes, Hooks hooks);
  ~PacketRouter() override;

  // PacketDistributor. attach() on an already-attached kind replaces its sink.
  // Do not call detach() from inside on_packet().
  void attach(OutputKind output, PacketSink& sink) override;
  void detach(OutputKind output) override;
  void subscribe(CanvasId canvas, PacketSink& sink) override;
  void unsubscribe(PacketSink& sink) override;

  // Called by the encoder side, in stream order per track. `publish_config`
  // supplies (and caches) the codec configuration for a track. Video belongs to
  // `canvas` and reaches only that canvas's sinks; audio is shared by all of
  // them and ignores `canvas`.
  void publish_config(const EncodedPacket& config, CanvasId canvas = CanvasId::Horizontal);
  void publish(const EncodedPacket& packet, CanvasId canvas = CanvasId::Horizontal);

  // The video encoder of `canvas` (or the shared audio encoder) was torn down:
  // forgets its cached configuration. Sinks that are still attached to it get no
  // more media until a keyframe of a new encoder arrives.
  void reset_video(CanvasId canvas);
  void reset_audio();

  bool has_outputs() const;
  // Whether any sink wants `canvas`: the demand for its video encoder.
  bool has_outputs(CanvasId canvas) const;
  // The attach(OutputKind) subscription; empty stats when there is none.
  OutputStats stats(OutputKind output) const;

  // Waits (up to `timeout`) until every attached output's queue has been handed
  // to its sink. Returns false on timeout.
  bool drain(std::chrono::milliseconds timeout);

  // Detaches everything and joins the delivery threads.
  void shutdown();

 private:
  struct Channel;
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace obsunix::media
