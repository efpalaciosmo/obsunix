#pragma once

// Generated media for fixtures. Deterministic: same arguments, same bytes.

#include <cstdint>
#include <vector>

#include "obsunix/media.hpp"

namespace obsunix::testing {

// Solid-color memory-backed frame. For Bgra8/Rgba8 the color is 0xAARRGGBB and
// is stored in the format's byte order; planar formats are filled with
// luma = low byte of `color`, chroma = 128.
VideoFrame make_test_video_frame(std::uint32_t width, std::uint32_t height,
                                 PixelFormat format, std::uint32_t color,
                                 MediaTime pts);

// Interleaved sine tone at amplitude `amplitude` (same on every channel).
AudioBlock make_sine_block(std::uint32_t sample_rate, ChannelLayout layout,
                           std::uint32_t frame_count, double frequency_hz,
                           float amplitude, MediaTime pts);

// A small, ordered encoded stream: video config, audio config, then
// `video_frames` video packets (keyframe every `gop` frames, 30 fps) and the
// audio packets covering the same span (AAC-like 1024-sample packets at
// 48 kHz). The payload bytes are placeholders, not decodable H.264/AAC; use
// them to exercise packet handling, rebasing, and keyframe rules. Track ids:
// video 1, audio 2.
std::vector<EncodedPacket> make_encoded_fixture(unsigned video_frames, unsigned gop);

}  // namespace obsunix::testing
