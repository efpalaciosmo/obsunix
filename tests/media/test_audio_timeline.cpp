#include <cmath>
#include <cstdlib>
#include <random>

#include "media_test_support.hpp"
#include "obsunix/media/audio_timeline.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"

using namespace obsunix;
using namespace obsunix::media;
using obsunix::testing::make_sine_block;

namespace {

constexpr std::uint32_t kRate = 48000, kChunk = 1024;

AudioBlock constant_block(std::uint32_t frames, float value, ChannelLayout layout = ChannelLayout::Stereo,
                          std::uint32_t rate = kRate) {
  AudioBlock b;
  b.sample_rate = rate;
  b.layout = layout;
  b.frame_count = frames;
  b.samples = std::make_shared<const std::vector<float>>(std::size_t{frames} * channel_count(layout), value);
  return b;
}

float peak(const AudioBlock& b) {
  float p = 0;
  for (float s : b.interleaved()) p = std::max(p, std::abs(s));
  return p;
}

}  // namespace

OBSUNIX_TEST(audio_chunks_have_a_fixed_shape_and_the_requested_timestamp) {
  AudioTimeline t(kRate, kChunk, 0, 24000);
  const AudioBlock chunk = t.pull(std::chrono::milliseconds(500));
  CHECK_EQ(chunk.frame_count, kChunk);
  CHECK(chunk.layout == ChannelLayout::Stereo);
  CHECK_EQ(chunk.sample_rate, kRate);
  CHECK(chunk.pts == std::chrono::milliseconds(500));
  CHECK_EQ(chunk.interleaved().size(), std::size_t{kChunk} * 2);
}

OBSUNIX_TEST(audio_without_input_is_continuous_silence) {
  AudioTimeline t(kRate, kChunk, 0, 24000);
  for (int i = 0; i < 5; ++i) CHECK(peak(t.pull({})) == 0.0f);
  CHECK_EQ(t.stats().chunks_pulled, std::uint64_t{5});
  CHECK_EQ(t.stats().silent_chunks, std::uint64_t{5});
}

OBSUNIX_TEST(audio_holds_back_until_the_jitter_buffer_is_filled) {
  AudioTimeline t(kRate, kChunk, 2048, 24000);
  t.push(constant_block(1024, 0.25f));
  CHECK(peak(t.pull({})) == 0.0f);  // below prefill: still silence, input kept
  t.push(constant_block(1024, 0.25f));
  CHECK(peak(t.pull({})) == 0.25f);  // prefill reached
  CHECK(peak(t.pull({})) == 0.25f);
}

OBSUNIX_TEST(audio_mute_and_gain_apply_to_the_next_chunk_even_for_queued_audio) {
  AudioTimeline t(kRate, kChunk, 0, 48000);
  t.push(constant_block(kChunk * 6, 0.5f));
  CHECK(peak(t.pull({})) == 0.5f);
  t.set_mic({.gain = 1.0f, .muted = true});
  const AudioBlock muted = t.pull({});
  CHECK(peak(muted) == 0.0f);
  CHECK_EQ(muted.frame_count, kChunk);  // same shape, same timing
  t.set_mic({.gain = 1.0f, .muted = false});
  CHECK(peak(t.pull({})) == 0.5f);
  t.set_mic({.gain = 3.0f, .muted = false});
  CHECK(peak(t.pull({})) == 1.0f);  // clamped
  t.set_mic({.gain = 0.5f, .muted = false});
  CHECK(peak(t.pull({})) == 0.25f);
}

OBSUNIX_TEST(audio_underrun_is_filled_with_silence_and_counted) {
  AudioTimeline t(kRate, kChunk, 0, 48000);
  t.push(constant_block(kChunk + 100, 0.5f));
  CHECK(peak(t.pull({})) == 0.5f);
  const AudioBlock partial = t.pull({});  // 100 real frames, then padding
  CHECK(partial.interleaved()[0] == 0.5f);
  CHECK(partial.interleaved()[199] == 0.5f);
  CHECK(partial.interleaved()[200] == 0.0f);
  CHECK(peak(t.pull({})) == 0.0f);
  CHECK(t.stats().underruns >= 1);
}

OBSUNIX_TEST(audio_mono_is_duplicated_to_both_channels) {
  AudioTimeline t(kRate, kChunk, 0, 48000);
  t.push(constant_block(kChunk, 0.3f, ChannelLayout::Mono));
  const AudioBlock c = t.pull({});
  CHECK(c.interleaved()[0] == 0.3f && c.interleaved()[1] == 0.3f);
  CHECK(c.interleaved()[2046] == 0.3f && c.interleaved()[2047] == 0.3f);
}

OBSUNIX_TEST(audio_resamples_to_the_output_rate_without_changing_pitch) {
  AudioTimeline t(kRate, kChunk, 0, 96000);
  // 0.1 s of 440 Hz at 44.1 kHz, delivered in 10 ms blocks.
  for (int i = 0; i < 10; ++i) {
    auto b = make_sine_block(44100, ChannelLayout::Stereo, 441, 440.0, 0.8f, {});
    // Make consecutive blocks phase continuous.
    auto s = std::make_shared<std::vector<float>>(*b.samples);
    for (std::uint32_t k = 0; k < 441; ++k) {
      const float v = 0.8f * std::sin(2.0 * 3.14159265358979 * 440.0 * (i * 441 + k) / 44100.0);
      (*s)[k * 2] = (*s)[k * 2 + 1] = v;
    }
    b.samples = s;
    t.push(b);
  }
  // 4410 input frames -> about 4800 output frames: four full chunks.
  int crossings = 0;
  float last = 0;
  std::size_t total = 0;
  for (int i = 0; i < 4; ++i) {
    const AudioBlock c = t.pull({});
    const auto s = c.interleaved();
    for (std::size_t k = 0; k < s.size(); k += 2) {
      if (last <= 0 && s[k] > 0) ++crossings;
      last = s[k];
    }
    total += c.frame_count;
    CHECK(peak(c) > 0.7f);
  }
  CHECK_EQ(total, std::size_t{4096});
  // 440 Hz over 4096/48000 s is about 37.5 rising crossings.
  CHECK(crossings >= 36 && crossings <= 39);
}

OBSUNIX_TEST(audio_discards_the_oldest_input_when_the_buffer_overflows) {
  AudioTimeline t(kRate, kChunk, 2048, 9600);  // 200 ms limit
  t.push(constant_block(kRate, 0.1f));         // one second at once
  CHECK(t.stats().overflow_frames > 0);
  int real = 0;
  for (int i = 0; i < 20; ++i) real += peak(t.pull({})) > 0.0f ? 1 : 0;
  CHECK(real <= 3);  // bounded by the prefill, not by the one second pushed
}

OBSUNIX_TEST(audio_reset_forgets_queued_input) {
  AudioTimeline t(kRate, kChunk, 0, 48000);
  t.push(constant_block(kChunk * 4, 0.5f));
  t.reset();
  CHECK(peak(t.pull({})) == 0.0f);
}

OBSUNIX_TEST(audio_tracks_fast_and_slow_capture_clocks_without_losing_sync) {
  // Two minutes of 10 ms callbacks. Without correction the source drifts
  // 120 ms in either direction, well beyond the buffer's headroom.
  for (const int skew : {-1000, 1000}) {
    AudioTimeline t(kRate, 480, 2160, 4800);
    auto b = constant_block(480, 0.25f);
    const auto period = MediaTime(10'000'000 - skew * 10);
    MediaTime next{};
    for (int i = 0; i < 12000; ++i) {
      const auto now = std::chrono::milliseconds(i * 10);
      while (next <= now) {
        b.pts = next;
        t.push(b);
        next += period;
      }
      const auto out = t.pull(now);
      CHECK(out.pts == now);
      if (i >= 6) REQUIRE(out.interleaved().back() == 0.25f);
    }
    const auto stats = t.stats();
    CHECK(stats.underruns == 0 && stats.overflow_frames == 0);
    CHECK(std::abs(stats.correction_ppm - skew) < 15);
    b.pts = std::chrono::seconds(1);  // source clock restarted
    t.push(b);
    CHECK(t.stats().correction_ppm == 0);
  }
}

OBSUNIX_TEST(audio_does_not_chase_an_isolated_late_timestamp) {
  AudioTimeline t(kRate, 480, 0, 4800);
  auto b = constant_block(480, 0.5f);
  for (int i = 0; i <= 200; ++i) {
    b.pts = std::chrono::milliseconds(i * 10 + (i == 200 ? 5 : 0));
    t.push(b);
    t.pull({});
  }
  CHECK(std::abs(t.stats().correction_ppm) < 50);
}

OBSUNIX_TEST(noise_suppression_falls_back_to_audio_at_an_unsupported_engine_rate) {
  AudioTimeline t(44100, kChunk, 0, 44100);
  t.set_mic({.gain = 2.0f, .noise_suppression = true});
  t.push(constant_block(kChunk, 0.2f, ChannelLayout::Mono, 44100));
  CHECK(t.stats().filter_failed);
  CHECK_EQ(peak(t.pull({})), 0.4f);
  t.set_mic({});
  CHECK(!t.stats().filter_failed);
}

OBSUNIX_TEST(deepfilter_suppresses_noise_and_never_replays_audio_after_a_reset) {
  // dev.sh stages the real model. Pure builds without LADSPA still run the
  // fallback and all the other audio tests.
  if (!std::getenv("OBSUNIX_DEEPFILTER_DIR")) return;
  AudioTimeline t(kRate, kChunk, 2160, kRate);
  t.set_mic({.noise_suppression = true});
  auto samples = std::make_shared<std::vector<float>>(24000);
  std::mt19937 random(42);
  for (auto& sample : *samples) sample = std::uniform_real_distribution<float>(-0.2f, 0.2f)(random);
  AudioBlock noise;
  noise.layout = ChannelLayout::Mono;
  noise.frame_count = samples->size();
  noise.samples = samples;
  t.push(noise);
  REQUIRE(obsunix::media::testing::wait_until([&] {
    return t.stats().filter_failed || t.stats().filter_ready_frames == noise.frame_count;
  }));
  REQUIRE(!t.stats().filter_failed);
  double power = 0;
  for (int i = 0; i < 18; ++i) {
    const auto at = std::chrono::nanoseconds(i * 1'000'000'000LL * kChunk / kRate);
    const auto out = t.pull(at);
    CHECK_EQ(out.pts, at);
    REQUIRE_EQ(out.frame_count, kChunk);
    if (i >= 8) {
      for (auto s : out.interleaved()) power += s * s;
    }
  }
  CHECK_EQ(t.stats().filtered_frames, 18 * kChunk);
  CHECK(t.filtered_level().has_value());
  CHECK(std::sqrt(power / (10 * kChunk * 2)) < 0.03);
  t.set_mic({.muted = true, .noise_suppression = true});
  CHECK_EQ(peak(t.pull({})), 0.0f);
  CHECK_EQ(t.stats().filter_ready_frames, 0u);
  CHECK(!t.filtered_level());
  t.set_mic({});
  CHECK(peak(t.pull({})) > 0.15f);
  t.set_mic({.noise_suppression = true});
  t.push(noise);
  t.reset();
  CHECK_EQ(peak(t.pull({})), 0.0f);
  t.set_mic({.gain = 2.0f});
  t.push(constant_block(3000, 0.125f));
  CHECK_EQ(peak(t.pull({})), 0.25f);
}
