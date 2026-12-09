#pragma once

// Decodes FLV bytes (what a test endpoint received) with GStreamer, so a test
// can show that the stream a player would get is valid: pictures with the
// expected size and colors, and audio with the expected level.

#include <cstdint>
#include <vector>

namespace obsunix::streaming::testing {

struct DecodedFlv {
  bool ok = false;  // the pipeline ran to the end of the data
  struct Picture {
    std::uint64_t pts_ns = 0;
    std::uint32_t width = 0, height = 0;
    std::uint8_t b = 0, g = 0, r = 0;  // center pixel
  };
  std::vector<Picture> pictures;
  std::uint32_t sample_rate = 0, channels = 0;
  std::vector<float> samples;  // interleaved

  double audio_rms(double from_s, double to_s) const;
};

DecodedFlv decode_flv(const std::vector<std::uint8_t>& flv);

}  // namespace obsunix::streaming::testing
