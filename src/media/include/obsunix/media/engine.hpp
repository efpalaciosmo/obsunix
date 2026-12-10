#pragma once

// The media engine (packet P3): composes the scene, keeps audio and video on
// one timeline, publishes the preview, and produces timestamped H.264/AAC
// packets for the recording and streaming outputs.
//
// Public interface in application values only. GStreamer stays inside the
// implementation. See src/media/README.md for the format assumptions and
// threading.

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"
#include "obsunix/media/compositor.hpp"
#include "obsunix/media/audio_timeline.hpp"
#include "obsunix/media/packet_router.hpp"
#include "obsunix/preview.hpp"
#include "obsunix/types.hpp"

namespace obsunix::media {

struct MediaConfig {
  // Canvas shared by the preview and the encoders (the "final framing").
  std::uint32_t width = 1280;
  std::uint32_t height = 720;
  std::uint32_t fps = 30;

  std::uint32_t video_bitrate_kbps = 3000;
  std::uint32_t audio_bitrate_kbps = 128;
  std::uint32_t keyframe_interval_frames = 60;  // 2 s at 30 fps

  std::uint32_t audio_sample_rate = 48000;
  std::uint32_t audio_chunk_frames = 1024;      // one AAC frame
  std::uint32_t audio_prefill_ms = 45;          // mic jitter buffer
  std::uint32_t audio_max_buffer_ms = 400;

  // Bound on each output's queue of encoded packets (see PacketRouter).
  std::size_t output_queue_limit_bytes = 8u * 1024 * 1024;

  // Encoder element names; empty = best installed software encoder.
  std::string video_encoder;
  std::string audio_encoder;

  // true: a thread calls advance_to() from the Clock. false: the caller drives
  // advance_to() (deterministic tests, offline rendering).
  bool run_thread = true;
};

struct MediaStats {
  std::uint64_t frames_composed = 0;      // scene frames produced (preview and encoder)
  std::uint64_t compositions = 0;         // frames that needed new pixel work
  std::uint64_t frames_skipped = 0;       // dropped catching up after a stall
  std::uint64_t source_frames_rejected = 0;  // invalid or from a replaced session
  std::uint64_t preview_frames_dropped = 0;  // replaced in the mailbox before the UI took them
  std::uint64_t video_packets = 0;
  std::uint64_t audio_packets = 0;
  std::uint64_t keyframes = 0;
  bool encoder_running = false;
  Layout layout = Layout::ScreenOnly;  // as last set
  MicSettings mic;                     // as last set; applied from the next audio chunk
  AudioStats audio;
  OutputStats recording;
  OutputStats streaming;
};

class MediaEngine final : public VideoSink, public AudioSink, public PacketDistributor {
 public:
  // Never fails because of missing encoders: the preview works without them.
  // Check encoder_info() before starting an output.
  static std::expected<std::unique_ptr<MediaEngine>, Reason> create(
      const MediaConfig& config, Clock& clock, PreviewMailbox& preview);

  ~MediaEngine() override;
  MediaEngine(const MediaEngine&) = delete;
  MediaEngine& operator=(const MediaEngine&) = delete;

  // Starts the media timeline at clock.now() and, with run_thread, the driving
  // thread. Idempotent.
  void start();
  // Stops composing, drains the encoder so queued packets reach the attached
  // outputs, then detaches them. Idempotent; also run by the destructor.
  void stop();

  // Produces every frame and audio chunk due up to `now` (a Clock time).
  // Returns the Clock time of the next due frame or chunk. Called by the engine's
  // thread when run_thread is set; otherwise by the owner.
  MediaTime advance_to(MediaTime now);

  // ---- scene state (thread-safe; applies from the next frame / audio chunk) ----
  void set_layout(Layout layout);
  Layout layout() const;
  void set_mic_settings(MicSettings mic);

  // ---- source lifecycle (call from the code that observes core state) ----
  // Declares the session whose frames or blocks are accepted for `slot`. The
  // last frame of the previous session stays on screen until the first frame of
  // the new one arrives. Frames of any other session are dropped. If no session
  // was declared, the first session seen is adopted.
  void activate_source(SourceSlot slot, SessionId session);
  // The source ended (removed, lost, or replacement cancelled and the old source
  // went away). Video slots go blank; the mic becomes silence. Ignored if
  // `session` is not the active one.
  void clear_source(SourceSlot slot, SessionId session);

  // ---- VideoSink / AudioSink (thread-safe, non-blocking) ----
  void on_video_frame(SourceSlot slot, SessionId session, const VideoFrame& frame) override;
  void on_audio_block(SessionId session, const AudioBlock& block) override;

  // ---- PacketDistributor ----
  void attach(OutputKind output, PacketSink& sink) override;
  void detach(OutputKind output) override;
  // Only the horizontal canvas is encoded: vertical sinks get nothing yet.
  void subscribe(CanvasId canvas, PacketSink& sink) override;
  void unsubscribe(PacketSink& sink) override;

  // Encoders the engine would use, or why none can be used.
  std::expected<std::string, Reason> encoder_summary() const;

  // Called (from an engine or encoder thread) when encoding cannot run or
  // stops: attached outputs receive nothing more until they re-attach.
  void set_fault_handler(std::function<void(const Reason&)> handler);

  MediaStats stats() const;
  const MediaConfig& config() const noexcept;

 private:
  struct Impl;
  explicit MediaEngine(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::media
