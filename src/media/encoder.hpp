#pragma once

// GStreamer-backed H.264/AAC encoder. Private to the media engine: no
// GStreamer type leaves this header's implementation.

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "obsunix/media.hpp"
#include "obsunix/types.hpp"

namespace obsunix::media {

struct EncoderTarget;

struct EncoderConfig {
  // Which branches the graph has. The engine runs one video-only graph per
  // canvas and one audio-only graph shared by all of them.
  bool video = true;
  bool audio = true;
  std::uint32_t width = 1280;
  std::uint32_t height = 720;
  std::uint32_t fps = 30;
  std::uint32_t video_bitrate_kbps = 3000;
  std::uint32_t audio_bitrate_kbps = 128;
  std::uint32_t sample_rate = 48000;
  std::uint32_t keyframe_interval_frames = 60;
  // Offline rendering: push_* waits for the encoder instead of dropping the
  // oldest queued video frame. Only for engines driven by advance_to().
  bool blocking = false;
};

struct EncoderInfo {
  std::string video_element;  // e.g. "x264enc", "openh264enc"
  std::string audio_element;  // e.g. "avenc_aac", "fdkaacenc"
  bool hardware = false;
  // GStreamer chain taking system-memory BGRA to what the video encoder reads.
  std::string video_convert;
};

// Initializes GStreamer once. Returns false (with a reason) if it cannot.
std::expected<void, Reason> ensure_gstreamer();

// Names of the H.264 / AAC encoder elements installed, best choice first
// (hardware before software). Installed does not mean usable on this machine.
std::vector<std::string> installed_video_encoders();
std::vector<std::string> installed_audio_encoders();

// Picks encoders. With no override the video encoder is the first GPU encoder
// that actually encodes a test picture here (NVIDIA, then VA-API for AMD and
// Intel, then Intel Quick Sync), else the best software one. The override
// "software" and `allow_hardware = false` skip the GPU. Test results are cached.
std::expected<EncoderInfo, Reason> select_encoders(const std::string& video_override,
                                                   const std::string& audio_override,
                                                   bool allow_hardware = true);

// A running encode graph, with either or both of:
//   BGRA frames -> videoconvert -> H.264 -> h264parse (avc, au) -> packets
//   F32 stereo  -> audioconvert -> AAC -> aacparse (raw)        -> packets
// Callbacks run on GStreamer streaming threads.
class EncoderPipeline {
 public:
  struct Callbacks {
    std::function<void(EncodedPacket)> config;  // once per track (or on change)
    std::function<void(EncodedPacket)> packet;
    std::function<void(Reason)> fault;          // pipeline error
  };

  static std::expected<std::unique_ptr<EncoderPipeline>, Reason> create(
      const EncoderConfig& config, const EncoderInfo& info, MediaTime origin,
      Callbacks callbacks);

  ~EncoderPipeline();
  EncoderPipeline(const EncoderPipeline&) = delete;
  EncoderPipeline& operator=(const EncoderPipeline&) = delete;

  // `pts` is relative to the engine's origin. The composed frame must be packed
  // Bgra8 at the configured size; its storage is shared, not copied.
  // Borrow a writable VA surface until the next prepare_target(). The encoder
  // uses it only when the compositor marks it written, otherwise it uses BGRA.
  EncoderTarget* prepare_target();
  bool push_video(const VideoFrame& frame, MediaTime pts);
  void push_audio(const AudioBlock& chunk, MediaTime pts);

  // Asks the video encoder for an immediate keyframe.
  void request_keyframe();

  // Sends end-of-stream and waits (bounded) for the encoders to drain, so every
  // queued packet has been delivered. The pipeline cannot be used afterwards.
  bool finish();

  std::uint64_t video_frames_pushed() const;

  struct Impl;  // opaque

 private:
  explicit EncoderPipeline(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::media
