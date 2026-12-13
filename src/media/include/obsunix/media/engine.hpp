#pragma once

// The media engine (packet P3): composes the active scene onto the horizontal
// and vertical canvases, keeps audio and video on one timeline, publishes a
// preview per canvas, and produces timestamped H.264/AAC packets for the
// recording and streaming outputs.
//
// Public interface in application values only. GStreamer stays inside the
// implementation. See src/media/README.md for the format assumptions and
// threading.

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"
#include "obsunix/media/compositor.hpp"
#include "obsunix/media/audio_timeline.hpp"
#include "obsunix/media/packet_router.hpp"
#include "obsunix/preview.hpp"
#include "obsunix/scene.hpp"
#include "obsunix/types.hpp"

namespace obsunix::media {

struct MediaConfig {
  // Size of the horizontal canvas, shared by its preview and encoder (the
  // "final framing"). The vertical canvas is the same size turned on its side.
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

  // Encoder element names; empty = best that works (see use_gpu). "software" as
  // the video encoder forces a software one.
  std::string video_encoder;
  std::string audio_encoder;

  // Encode and compose on the GPU when it can, else in software.
  bool use_gpu = true;

  // true: a thread calls advance_to() from the Clock. false: the caller drives
  // advance_to() (deterministic tests, offline rendering).
  bool run_thread = true;
};

struct CanvasStats {
  std::uint64_t compositions = 0;  // pictures that needed new pixel work
  std::uint64_t preview_frames_dropped = 0;  // replaced in the mailbox before the UI took them
  std::uint64_t video_packets = 0;
  std::uint64_t video_bytes = 0;  // encoded payload, counted once per canvas
  std::uint64_t direct_frames = 0;  // encoder input from a GPU surface
  std::uint64_t keyframes = 0;
  std::uint64_t encoder_starts = 0;  // video encoders created for this canvas
  bool encoder_running = false;
};

struct MediaStats {
  std::uint64_t frames_composed = 0;      // ticks of the frame clock
  std::uint64_t compositions = 0;         // new pixel work, both canvases
  std::uint64_t frames_skipped = 0;       // dropped catching up after a stall
  std::uint64_t source_frames_rejected = 0;  // invalid or from a replaced session
  std::uint64_t preview_frames_dropped = 0;  // horizontal preview
  std::uint64_t video_packets = 0;        // both canvases
  std::uint64_t audio_packets = 0;
  std::uint64_t audio_bytes = 0;  // shared AAC payload
  std::uint64_t keyframes = 0;            // both canvases
  bool encoder_running = false;           // any encoder, audio included
  std::array<CanvasStats, 2> canvases;    // indexed by canvas_index()
  Layout layout = Layout::ScreenOnly;     // preset of the scene last set
  MicSettings mic;                     // as last set; applied from the next audio chunk
  AudioStats audio;                    // microphone
  AudioStats system_audio;
  OutputStats recording;
  OutputStats streaming;
};

class MediaEngine final : public VideoSink, public AudioSink, public PacketDistributor {
 public:
  // Never fails because of missing encoders: the previews work without them.
  // Check encoder_summary() before starting an output. Without `vertical` the
  // vertical canvas is composed only while it has a subscriber.
  static std::expected<std::unique_ptr<MediaEngine>, Reason> create(
      const MediaConfig& config, Clock& clock, PreviewMailbox& horizontal,
      PreviewMailbox* vertical = nullptr);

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

  // ---- output format (thread-safe) ----
  // Changes the size of the horizontal canvas (the vertical one follows), the
  // frame rate and the video bitrate, with a keyframe every two seconds. Meant
  // for when no output is attached: a running video encoder is replaced, which
  // an output in the middle of a stream or file cannot follow.
  std::expected<void, Reason> set_video(std::uint32_t width, std::uint32_t height,
                                        std::uint32_t fps, std::uint32_t bitrate_kbps);

  // ---- scene state (thread-safe; applies from the next frame / audio chunk) ----
  // The layers to compose on both canvases (CoreMediaBinder passes the core's
  // active scene).
  void set_scene(const Scene& scene);
  // set_scene() with a layout preset on both canvases.
  void set_layout(Layout layout);
  Layout layout() const;
  void set_mic_settings(MicSettings mic);
  std::optional<float> filtered_mic_level() const;
  void set_system_audio_settings(MicSettings settings);
  // How overlays are drawn; without one they are left out. Set it before the
  // first scene. Overlays are drawn on the thread that calls set_scene() or
  // set_video(), not on the media thread.
  void set_overlay_rasterizer(std::shared_ptr<OverlayRasterizer> rasterizer);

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
  void on_audio_block(SourceSlot slot, SessionId session, const AudioBlock& block) override;

  // ---- PacketDistributor ----
  // attach() is the horizontal canvas. Each canvas has its own video encoder,
  // running only while it has a sink; one audio encoder serves them all.
  void attach(OutputKind output, PacketSink& sink) override;
  void detach(OutputKind output) override;
  void subscribe(CanvasId canvas, PacketSink& sink) override;
  void unsubscribe(PacketSink& sink) override;

  // Encoders the engine would use, or why none can be used.
  std::expected<std::string, Reason> encoder_summary() const;
  // What composes the canvases: "software", or the GPU (known once the media
  // timeline has run).
  std::string compositor_summary() const;
  // True while a source frame in a DMA-BUF is read by the GPU where it is, so a
  // capture need not copy it into memory first.
  bool reads_dmabuf() const;

  // Called (from an engine or encoder thread) when encoding cannot run or
  // stops. A video encoder fault carries its canvas and silences the sinks of
  // that canvas only; without a canvas (audio, or no encoder at all) every sink
  // is silenced. They receive nothing more until they re-attach.
  using FaultHandler = std::function<void(const Reason&, std::optional<CanvasId>)>;
  void set_fault_handler(FaultHandler handler);

  MediaStats stats() const;
  const MediaConfig& config() const noexcept;

 private:
  struct Impl;
  explicit MediaEngine(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::media
