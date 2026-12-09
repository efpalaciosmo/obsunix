#include "obsunix/media.hpp"

#include <algorithm>

namespace obsunix {

AudioBlock make_silence(std::uint32_t sample_rate, ChannelLayout layout,
                        std::uint32_t frame_count, MediaTime pts) {
  AudioBlock block;
  block.sample_rate = sample_rate;
  block.layout = layout;
  block.frame_count = frame_count;
  block.pts = pts;
  block.samples = std::make_shared<const std::vector<float>>(
      static_cast<std::size_t>(frame_count) * channel_count(layout), 0.0f);
  return block;
}

AudioBlock apply_mic_settings(const AudioBlock& block, const MicSettings& mic) {
  if (mic.muted || mic.gain == 0.0f) {
    return make_silence(block.sample_rate, block.layout, block.frame_count,
                        block.pts);
  }
  AudioBlock out = block;
  auto scaled = std::make_shared<std::vector<float>>(block.interleaved().begin(),
                                                     block.interleaved().end());
  for (float& s : *scaled) s = std::clamp(s * mic.gain, -1.0f, 1.0f);
  out.samples = std::move(scaled);
  return out;
}

}  // namespace obsunix
