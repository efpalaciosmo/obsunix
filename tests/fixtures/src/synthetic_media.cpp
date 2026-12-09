#include "obsunix/testing/synthetic_media.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace obsunix::testing {

VideoFrame make_test_video_frame(std::uint32_t width, std::uint32_t height,
                                 PixelFormat format, std::uint32_t color,
                                 MediaTime pts) {
  VideoFrame frame;
  frame.width = width;
  frame.height = height;
  frame.format = format;
  frame.pts = pts;

  std::vector<std::byte> bytes;
  auto fill = [&](std::size_t count, std::uint8_t value) {
    bytes.insert(bytes.end(), count, static_cast<std::byte>(value));
  };

  switch (format) {
    case PixelFormat::Bgra8:
    case PixelFormat::Rgba8: {
      const std::uint8_t a = color >> 24, r = color >> 16, g = color >> 8, b = color;
      frame.planes[0] = {0, width * 4};
      for (std::size_t i = 0; i < std::size_t{width} * height; ++i) {
        const std::uint8_t px[4] = {format == PixelFormat::Bgra8 ? b : r, g,
                                    format == PixelFormat::Bgra8 ? r : b, a};
        for (auto v : px) bytes.push_back(static_cast<std::byte>(v));
      }
      break;
    }
    case PixelFormat::Nv12: {
      frame.planes[0] = {0, width};
      fill(std::size_t{width} * height, static_cast<std::uint8_t>(color));
      frame.planes[1] = {bytes.size(), width};  // interleaved CbCr, half height
      fill(std::size_t{width} * ((height + 1) / 2), 128);
      break;
    }
    case PixelFormat::I420: {
      const std::uint32_t cw = (width + 1) / 2, ch = (height + 1) / 2;
      frame.planes[0] = {0, width};
      fill(std::size_t{width} * height, static_cast<std::uint8_t>(color));
      frame.planes[1] = {bytes.size(), cw};
      fill(std::size_t{cw} * ch, 128);
      frame.planes[2] = {bytes.size(), cw};
      fill(std::size_t{cw} * ch, 128);
      break;
    }
  }
  frame.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
  return frame;
}

AudioBlock make_sine_block(std::uint32_t sample_rate, ChannelLayout layout,
                           std::uint32_t frame_count, double frequency_hz,
                           float amplitude, MediaTime pts) {
  const auto channels = channel_count(layout);
  auto samples = std::make_shared<std::vector<float>>();
  samples->reserve(std::size_t{frame_count} * channels);
  for (std::uint32_t i = 0; i < frame_count; ++i) {
    const auto t = static_cast<double>(i) / sample_rate;
    const auto v = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency_hz * t));
    for (std::uint32_t c = 0; c < channels; ++c) samples->push_back(v);
  }
  AudioBlock block;
  block.sample_rate = sample_rate;
  block.layout = layout;
  block.frame_count = frame_count;
  block.pts = pts;
  block.samples = std::move(samples);
  return block;
}

std::vector<EncodedPacket> make_encoded_fixture(unsigned video_frames, unsigned gop) {
  using namespace std::chrono;
  auto payload = [](std::size_t n, std::uint8_t seed) {
    return std::make_shared<const std::vector<std::byte>>(n, static_cast<std::byte>(seed));
  };
  constexpr std::uint32_t kVideoTrack = 1, kAudioTrack = 2;

  std::vector<EncodedPacket> packets;
  packets.push_back({TrackKind::Video, kVideoTrack, Codec::H264, {}, {}, {}, false, true, payload(8, 0x67)});
  packets.push_back({TrackKind::Audio, kAudioTrack, Codec::Aac, {}, {}, {}, false, true, payload(2, 0x12)});

  const MediaTime frame_duration = duration_cast<MediaTime>(duration<double>(1.0 / 30.0));
  const MediaTime audio_duration = duration_cast<MediaTime>(duration<double>(1024.0 / 48000.0));
  const MediaTime span = frame_duration * video_frames;

  struct Timed { MediaTime pts; EncodedPacket packet; };
  std::vector<Timed> timed;
  for (unsigned i = 0; i < video_frames; ++i) {
    const MediaTime pts = frame_duration * i;
    const bool key = gop != 0 && i % gop == 0;
    timed.push_back({pts, {TrackKind::Video, kVideoTrack, Codec::H264, pts, pts, frame_duration, key,
                           false, payload(key ? 64 : 16, key ? 0x65 : 0x41)}});
  }
  for (MediaTime pts{}; pts < span; pts += audio_duration) {
    timed.push_back({pts, {TrackKind::Audio, kAudioTrack, Codec::Aac, pts, pts, audio_duration, false,
                           false, payload(32, 0x21)}});
  }
  // Interleave by presentation time; video first on ties (stable sort).
  std::stable_sort(timed.begin(), timed.end(),
                   [](const Timed& a, const Timed& b) { return a.pts < b.pts; });
  for (auto& t : timed) packets.push_back(std::move(t.packet));
  return packets;
}

}  // namespace obsunix::testing
