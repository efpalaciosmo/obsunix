#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "obsunix/types.hpp"

namespace obsunix {

// ---------------------------------------------------------------- clock ----

// Position on the shared monotonic media timeline. Source timestamps are
// converted onto this timeline by the media engine; the core only reads it.
using MediaTime = std::chrono::nanoseconds;

class Clock {
 public:
  virtual ~Clock() = default;
  virtual MediaTime now() const = 0;
};

class SteadyClock final : public Clock {
 public:
  MediaTime now() const override {
    return std::chrono::duration_cast<MediaTime>(
        std::chrono::steady_clock::now().time_since_epoch());
  }
};

// ---------------------------------------------------------------- video ----

enum class PixelFormat : std::uint8_t { Bgra8, Rgba8, Nv12, I420 };

constexpr std::uint8_t plane_count(PixelFormat format) noexcept {
  switch (format) {
    case PixelFormat::Nv12: return 2;
    case PixelFormat::I420: return 3;
    default: return 1;
  }
}

// A packed single-plane frame in a DMA-BUF, which a GPU can read in place. The
// descriptor belongs to the storage and stays open as long as it does.
struct DmaBuf {
  int fd = -1;
  std::uint32_t offset = 0;
  std::uint32_t stride = 0;
  std::uint64_t modifier = 0;  // DRM format modifier; 0 is linear
};

// Owner of frame memory. A VideoFrame holds a shared reference, so the bytes
// stay valid for as long as any copy of the frame exists. Memory-backed storage
// is the baseline; texture or DMA-BUF storage can subclass this and must keep
// the same lifetime rule.
class FrameStorage {
 public:
  virtual ~FrameStorage() = default;
  virtual std::span<const std::byte> bytes() const noexcept = 0;
  // The size of bytes(), without bringing GPU memory within the CPU's reach.
  virtual std::size_t size() const noexcept { return bytes().size(); }
  // Set when the same pixels can also be read by a GPU where they are.
  virtual std::optional<DmaBuf> dmabuf() const noexcept { return std::nullopt; }
};

class MemoryFrameStorage final : public FrameStorage {
 public:
  explicit MemoryFrameStorage(std::vector<std::byte> data)
      : data_(std::move(data)) {}
  std::span<const std::byte> bytes() const noexcept override { return data_; }

 private:
  std::vector<std::byte> data_;
};

struct VideoPlane {
  std::size_t offset = 0;    // from the start of storage
  std::uint32_t stride = 0;  // bytes per row

  bool operator==(const VideoPlane&) const = default;
};

struct VideoFrame {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  PixelFormat format = PixelFormat::Bgra8;
  MediaTime pts{};  // presentation time on the media timeline
  std::array<VideoPlane, 3> planes{};
  std::shared_ptr<const FrameStorage> storage;

  // Bytes from the start of `plane` to the end of storage; empty if the plane
  // does not exist or lies outside the storage.
  std::span<const std::byte> plane_bytes(std::size_t plane) const noexcept {
    if (!storage || plane >= plane_count(format)) return {};
    const auto all = storage->bytes();
    const auto offset = planes[plane].offset;
    return offset <= all.size() ? all.subspan(offset) : std::span<const std::byte>{};
  }
};

// ---------------------------------------------------------------- audio ----

enum class ChannelLayout : std::uint8_t { Mono, Stereo };

constexpr std::uint32_t channel_count(ChannelLayout layout) noexcept {
  return layout == ChannelLayout::Mono ? 1u : 2u;
}

// Interleaved 32-bit float samples in [-1, 1]; samples.size() ==
// frame_count * channel_count(layout). Shared ownership as for video frames.
struct AudioBlock {
  std::uint32_t sample_rate = 48000;
  ChannelLayout layout = ChannelLayout::Stereo;
  std::uint32_t frame_count = 0;
  MediaTime pts{};
  std::shared_ptr<const std::vector<float>> samples;

  std::span<const float> interleaved() const noexcept {
    return samples ? std::span<const float>{*samples} : std::span<const float>{};
  }
};

// A block of zero samples with the same shape and timing a real block would
// have. Disconnected or muted input is published as silence so outputs that
// continue keep timestamp continuity.
AudioBlock make_silence(std::uint32_t sample_rate, ChannelLayout layout,
                        std::uint32_t frame_count, MediaTime pts);

// Applies the current gain and mute. Muted (or zero-gain) input becomes
// silence; otherwise samples are scaled and hard-clamped to [-1, 1]. Timing and
// shape are preserved. Does not modify the input block.
AudioBlock apply_mic_settings(const AudioBlock& block, const MicSettings& mic);

// -------------------------------------------------------------- packets ----

enum class TrackKind : std::uint8_t { Video, Audio };
enum class Codec : std::uint8_t { H264, Aac };

// One unit of encoded media. `codec_config` packets carry decoder
// configuration (e.g. SPS/PPS, AudioSpecificConfig). Timestamps are on the
// media timeline; each output rebases them for its own container or protocol.
struct EncodedPacket {
  TrackKind track = TrackKind::Video;
  std::uint32_t track_id = 0;
  Codec codec = Codec::H264;
  MediaTime pts{};
  MediaTime dts{};
  MediaTime duration{};
  bool keyframe = false;       // video: decodable start point
  bool codec_config = false;   // header/configuration, not media payload
  std::shared_ptr<const std::vector<std::byte>> data;
};

}  // namespace obsunix
