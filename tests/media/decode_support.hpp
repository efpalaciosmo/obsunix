#pragma once

// Decodes the engine's packets with whatever H.264/AAC decoders GStreamer has,
// so tests can inspect the pictures and samples a player would see.

#include <cstdint>
#include <vector>

#include "obsunix/media.hpp"

namespace obsunix::media::testing {

struct DecodedFrame {
  MediaTime pts{};  // rebased: the first packet's timestamp is zero
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> bgra;
};

struct DecodedAudio {
  std::uint32_t sample_rate = 0;
  std::uint32_t channels = 0;
  std::vector<float> samples;  // interleaved

  // RMS over [from, to) seconds of decoded audio, over all channels.
  double rms(double from, double to) const;
};

// `packets` must begin with the video and audio config packets. Returns an empty
// vector if decoding failed.
std::vector<DecodedFrame> decode_video(const std::vector<EncodedPacket>& packets);
DecodedAudio decode_audio(const std::vector<EncodedPacket>& packets);

}  // namespace obsunix::media::testing
