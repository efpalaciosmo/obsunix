#pragma once

// Sits between the capture adapters and the media engine. Frames pass straight
// through; the feed additionally keeps the newest frame of a capture session
// the core has not made current yet and replays it once the core does.
//
// Why: an adapter reports `opened` and starts delivering frames immediately, but
// the core only learns of it at its next pump(), and the media engine accepts
// frames of the current session only. During a replacement the first picture of
// the new source can therefore arrive while the engine still ignores it. A
// screen share that never changes may not send another frame, so without the
// replay the replacement would stay on the old picture.

#include <array>
#include <mutex>
#include <optional>

#include "obsunix/adapters.hpp"
#include "obsunix/core.hpp"

namespace obsunix::app {

class SourceFeed final : public VideoSink, public AudioSink, public StateObserver {
 public:
  // Either sink may be null (no media engine in this build).
  SourceFeed(VideoSink* video, AudioSink* audio) : video_(video), audio_(audio) {}

  void on_video_frame(SourceSlot slot, SessionId session, const VideoFrame& frame) override;
  void on_audio_block(SourceSlot slot, SessionId session, const AudioBlock& block) override;

  // Subscribe after the component that activates sources in the engine
  // (media::CoreMediaBinder): updates reach observers in subscription order.
  void on_snapshot(const Snapshot& snapshot) override;
  void on_update(const Update& update) override;

 private:
  struct Held {
    SessionId session;
    VideoFrame frame;
  };

  void observe(const SourceState& source);

  VideoSink* const video_;
  AudioSink* const audio_;

  std::mutex mu_;
  std::array<SessionId, kSlotCount> current_{};         // Active session per slot
  std::array<std::optional<Held>, kSlotCount> held_{};  // newest frame of a not-yet-current session
};

}  // namespace obsunix::app
