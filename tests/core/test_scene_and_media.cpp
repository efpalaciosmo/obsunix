// Scene rules and media value helpers.

#include <algorithm>
#include <thread>

#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"

using namespace obsunix;
using namespace obsunix::testing;

namespace {

Snapshot with_sources(Layout layout, SourceStatus screen, SourceStatus camera) {
  Snapshot s;
  s.scene.layout = layout;
  s.source(SourceSlot::Screen).status = screen;
  s.source(SourceSlot::Camera).status = camera;
  return s;
}

}  // namespace

OBSUNIX_TEST(single_source_layouts_show_only_the_selected_source) {
  using S = SourceStatus;
  const auto both = [](Layout l) { return with_sources(l, S::Active, S::Active); };

  auto v = scene_visibility(both(Layout::ScreenOnly));
  CHECK(v.screen); CHECK(!v.camera);
  v = scene_visibility(both(Layout::CameraOnly));
  CHECK(!v.screen); CHECK(v.camera);
  v = scene_visibility(both(Layout::ScreenWithCameraOverlay));
  CHECK(v.screen); CHECK(v.camera);
}

OBSUNIX_TEST(overlay_layout_degrades_to_whichever_source_is_available) {
  using S = SourceStatus;
  auto v = scene_visibility(with_sources(Layout::ScreenWithCameraOverlay, S::Active, S::Unavailable));
  CHECK(v.screen); CHECK(!v.camera);
  v = scene_visibility(with_sources(Layout::ScreenWithCameraOverlay, S::Unavailable, S::Active));
  CHECK(!v.screen); CHECK(v.camera);
  v = scene_visibility(with_sources(Layout::ScreenWithCameraOverlay, S::Failed, S::Disabled));
  CHECK(!v.any());  // empty state
  v = scene_visibility(with_sources(Layout::ScreenOnly, S::Opening, S::Active));
  CHECK(!v.any());
}

OBSUNIX_TEST(layout_and_mic_changes_publish_scene_updates) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  client.issue(SetLayout{Layout::CameraOnly});
  client.issue(SetMicGain{2.5f});
  client.issue(SetMicMuted{true});

  CHECK_EQ(client.state().scene.layout, Layout::CameraOnly);
  CHECK_EQ(client.state().scene.mic.gain, 2.5f);
  CHECK(client.state().scene.mic.muted);
  CHECK_EQ(client.updates().size(), 3u);
  CHECK(client.mirrors_core());

  // Repeating a setting changes nothing, so it publishes nothing.
  client.clear_updates();
  client.issue(SetLayout{Layout::CameraOnly});
  client.issue(SetMicMuted{true});
  CHECK(client.updates().empty());
}

OBSUNIX_TEST(mic_gain_outside_the_range_is_rejected) {
  FakeBackends fakes;
  Core core(fakes.adapters(), fakes.clock);
  HeadlessClient client(core);

  for (float bad : {-0.1f, MicSettings::kMaxGain + 0.1f, std::numeric_limits<float>::quiet_NaN(),
                    std::numeric_limits<float>::infinity()}) {
    CHECK(client.rejection(client.issue(SetMicGain{bad})).has_value());
  }
  CHECK(!client.rejection(client.issue(SetMicGain{0.0f})).has_value());
  CHECK(!client.rejection(client.issue(SetMicGain{MicSettings::kMaxGain})).has_value());
  CHECK_EQ(client.state().scene.mic.gain, MicSettings::kMaxGain);
}

OBSUNIX_TEST(muted_input_becomes_silence_with_unchanged_shape_and_timing) {
  const auto tone = make_sine_block(48000, ChannelLayout::Stereo, 480, 440.0, 0.5f, std::chrono::milliseconds(20));
  const auto out = apply_mic_settings(tone, MicSettings{1.0f, true});

  CHECK_EQ(out.frame_count, tone.frame_count);
  CHECK_EQ(out.pts, tone.pts);
  CHECK_EQ(out.layout, tone.layout);
  CHECK_EQ(out.interleaved().size(), tone.interleaved().size());
  CHECK(std::all_of(out.interleaved().begin(), out.interleaved().end(), [](float s) { return s == 0.0f; }));
  CHECK(std::any_of(tone.interleaved().begin(), tone.interleaved().end(), [](float s) { return s != 0.0f; }));
}

OBSUNIX_TEST(gain_scales_samples_and_clamps) {
  const auto tone = make_sine_block(48000, ChannelLayout::Mono, 480, 440.0, 0.4f, {});
  const auto doubled = apply_mic_settings(tone, MicSettings{2.0f, false});
  REQUIRE_EQ(doubled.interleaved().size(), tone.interleaved().size());
  for (std::size_t i = 0; i < tone.interleaved().size(); ++i) {
    CHECK_EQ(doubled.interleaved()[i], std::clamp(tone.interleaved()[i] * 2.0f, -1.0f, 1.0f));
  }
  const auto loud = apply_mic_settings(tone, MicSettings{MicSettings::kMaxGain, false});
  for (float s : loud.interleaved()) CHECK(s >= -1.0f && s <= 1.0f);
  CHECK(tone.interleaved()[10] != doubled.interleaved()[10]);  // input untouched
}

OBSUNIX_TEST(a_mute_transition_is_audible_then_silent_with_continuous_timestamps) {
  // Two consecutive 10 ms blocks; the mic is muted between them.
  const auto first = make_sine_block(48000, ChannelLayout::Stereo, 480, 1000.0, 0.5f, std::chrono::milliseconds(0));
  const auto second = make_sine_block(48000, ChannelLayout::Stereo, 480, 1000.0, 0.5f, std::chrono::milliseconds(10));
  const auto heard = apply_mic_settings(first, MicSettings{1.0f, false});
  const auto muted = apply_mic_settings(second, MicSettings{1.0f, true});

  CHECK(std::any_of(heard.interleaved().begin(), heard.interleaved().end(), [](float s) { return s != 0.0f; }));
  CHECK(std::all_of(muted.interleaved().begin(), muted.interleaved().end(), [](float s) { return s == 0.0f; }));
  CHECK_EQ(muted.pts, heard.pts + std::chrono::milliseconds(10));
}

OBSUNIX_TEST(silence_has_the_requested_shape) {
  const auto s = make_silence(44100, ChannelLayout::Mono, 100, std::chrono::seconds(1));
  CHECK_EQ(s.interleaved().size(), 100u);
  CHECK_EQ(s.sample_rate, 44100u);
  CHECK_EQ(s.pts, std::chrono::nanoseconds(std::chrono::seconds(1)));
}

OBSUNIX_TEST(memory_frames_describe_planes_and_outlive_their_producer) {
  VideoFrame kept;
  {
    const auto producer = make_test_video_frame(64, 32, PixelFormat::Nv12, 0x80, std::chrono::milliseconds(5));
    kept = producer;  // the producer's copy goes out of scope
  }
  REQUIRE(kept.storage != nullptr);
  CHECK_EQ(kept.width, 64u);
  CHECK_EQ(kept.planes[0].offset, 0u);
  CHECK_EQ(kept.planes[0].stride, 64u);
  CHECK_EQ(kept.planes[1].offset, std::size_t{64} * 32);
  CHECK_EQ(kept.plane_bytes(0).size(), std::size_t{64} * 32 + std::size_t{64} * 16);
  CHECK_EQ(kept.plane_bytes(1).size(), std::size_t{64} * 16);
  CHECK_EQ(kept.plane_bytes(0)[0], std::byte{0x80});
  CHECK_EQ(kept.plane_bytes(1)[0], std::byte{128});
  CHECK(kept.plane_bytes(2).empty());  // NV12 has two planes

  const auto bgra = make_test_video_frame(4, 2, PixelFormat::Bgra8, 0xFF102030, {});
  CHECK_EQ(bgra.plane_bytes(0).size(), std::size_t{4} * 2 * 4);
  CHECK_EQ(bgra.plane_bytes(0)[0], std::byte{0x30});  // B
  CHECK_EQ(bgra.plane_bytes(0)[2], std::byte{0x10});  // R
  CHECK_EQ(bgra.plane_bytes(0)[3], std::byte{0xFF});  // A
}

OBSUNIX_TEST(encoded_fixture_starts_with_config_then_a_keyframe_and_keeps_track_identity) {
  const auto packets = make_encoded_fixture(90, 30);
  REQUIRE(packets.size() > 92);
  CHECK(packets[0].codec_config); CHECK_EQ(packets[0].track, TrackKind::Video);
  CHECK(packets[1].codec_config); CHECK_EQ(packets[1].track, TrackKind::Audio);

  const EncodedPacket* first_video = nullptr;
  std::size_t keyframes = 0, video = 0, audio = 0;
  MediaTime last_video{-1}, last_audio{-1};
  for (const auto& p : packets) {
    if (p.codec_config) continue;
    if (p.track == TrackKind::Video) {
      if (!first_video) first_video = &p;
      CHECK_EQ(p.track_id, 1u);
      CHECK(p.dts > last_video);
      last_video = p.dts;
      keyframes += p.keyframe;
      ++video;
    } else {
      CHECK_EQ(p.track_id, 2u);
      CHECK(p.dts > last_audio);
      last_audio = p.dts;
      ++audio;
    }
    CHECK(p.data && !p.data->empty());
  }
  REQUIRE(first_video != nullptr);
  CHECK(first_video->keyframe);
  CHECK_EQ(video, 90u);
  CHECK_EQ(keyframes, 3u);
  CHECK(audio > 100);  // ~3 s of 1024-sample packets at 48 kHz
}

OBSUNIX_TEST(preview_mailbox_keeps_only_the_newest_frame) {
  PreviewMailbox mailbox;
  CHECK(!mailbox.take().has_value());

  for (int i = 1; i <= 3; ++i) {
    mailbox.publish(make_test_video_frame(2, 2, PixelFormat::Rgba8, 0xFF000000, std::chrono::milliseconds(i)));
  }
  CHECK_EQ(mailbox.dropped(), 2u);  // a slow UI skipped two older frames
  const auto frame = mailbox.take();
  REQUIRE(frame.has_value());
  CHECK_EQ(frame->pts, std::chrono::nanoseconds(std::chrono::milliseconds(3)));
  CHECK(!mailbox.take().has_value());

  mailbox.publish(make_test_video_frame(2, 2, PixelFormat::Rgba8, 0, std::chrono::milliseconds(4)));
  CHECK_EQ(mailbox.dropped(), 2u);  // a frame that was taken is not a drop
}

OBSUNIX_TEST(preview_mailbox_survives_concurrent_publish_and_take) {
  PreviewMailbox mailbox;
  constexpr int kFrames = 500;
  std::thread producer([&] {
    for (int i = 1; i <= kFrames; ++i) {
      mailbox.publish(make_test_video_frame(2, 2, PixelFormat::Rgba8, 0, std::chrono::milliseconds(i)));
    }
  });
  MediaTime last{};
  std::uint64_t taken = 0;
  while (last < std::chrono::milliseconds(kFrames)) {
    if (auto f = mailbox.take()) {
      CHECK(f->pts > last);  // never goes backwards
      last = f->pts;
      ++taken;
    }
  }
  producer.join();
  CHECK_EQ(taken + mailbox.dropped(), std::uint64_t{kFrames});
}
