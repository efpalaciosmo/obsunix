#include <array>
#include <atomic>

#include "media_test_support.hpp"
#include "obsunix/media/packet_router.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"

using namespace obsunix;
using namespace obsunix::media;
using namespace obsunix::media::testing;
using obsunix::testing::make_encoded_fixture;

namespace {

struct Hooked {
  std::atomic<int> keyframe_requests{0};  // both canvases
  std::array<std::atomic<int>, 2> keyframes_by_canvas{};
  PacketRouter router;
  explicit Hooked(std::size_t limit = 1 << 20)
      : router(limit, {[this](CanvasId canvas) {
          ++keyframe_requests;
          ++keyframes_by_canvas[canvas_index(canvas)];
        }}) {}
};

// The fixture starts with the two configuration packets, then media.
void feed_configs(PacketRouter& r, const std::vector<EncodedPacket>& fx) {
  r.publish_config(fx[0]);
  r.publish_config(fx[1]);
}

}  // namespace

OBSUNIX_TEST(router_attach_before_the_stream_delivers_configs_then_the_first_keyframe) {
  Hooked h;
  CollectingSink sink;
  h.router.attach(OutputKind::Recording, sink);
  CHECK(h.router.has_outputs(CanvasId::Horizontal));
  CHECK(!h.router.has_outputs(CanvasId::Vertical));

  const auto fx = make_encoded_fixture(60, 30);
  feed_configs(h.router, fx);
  for (std::size_t i = 2; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));

  const auto got = sink.packets();
  REQUIRE(got.size() > 3);
  CHECK(got[0].codec_config && got[0].track == TrackKind::Video);
  CHECK(got[1].codec_config && got[1].track == TrackKind::Audio);
  CHECK(!got[2].codec_config && got[2].track == TrackKind::Video && got[2].keyframe);
  CHECK(got[2].pts == MediaTime{});
  h.router.shutdown();
  CHECK(!h.router.has_outputs());
}

OBSUNIX_TEST(router_late_attach_gets_headers_at_once_and_media_from_the_next_keyframe) {
  Hooked h;
  CollectingSink first;
  h.router.attach(OutputKind::Streaming, first);  // keeps the encoder "running"
  const auto fx = make_encoded_fixture(120, 30);
  feed_configs(h.router, fx);

  // Publish up to the middle of the second GOP (frame 40 of 30 fps).
  std::size_t i = 2;
  for (; i < fx.size(); ++i) {
    if (fx[i].track == TrackKind::Video && fx[i].pts >= std::chrono::milliseconds(1300)) break;
    h.router.publish(fx[i]);
  }

  CollectingSink late;
  const int before = h.keyframe_requests.load();
  h.router.attach(OutputKind::Recording, late);
  CHECK(h.keyframe_requests.load() > before);  // encoder is asked for a keyframe
  CHECK(wait_until([&] { return late.size() >= 2; }));
  {
    const auto got = late.packets();
    CHECK(got[0].codec_config && got[0].track == TrackKind::Video);
    CHECK(got[1].codec_config && got[1].track == TrackKind::Audio);
    CHECK_EQ(got.size(), std::size_t{2});  // nothing before a keyframe
  }

  for (; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));

  const auto got = late.packets();
  REQUIRE(got.size() > 3);
  const EncodedPacket& start = got[2];
  CHECK(start.track == TrackKind::Video && start.keyframe);
  // Frame 60: the next GOP boundary (the fixture rounds its frame duration to ns).
  CHECK(start.pts > std::chrono::milliseconds(1990) && start.pts < std::chrono::milliseconds(2010));
  for (std::size_t k = 2; k < got.size(); ++k) CHECK(got[k].pts >= start.pts);
  // Audio starts no earlier than the keyframe and is present afterwards.
  bool audio = false;
  for (const auto& p : got) audio = audio || (p.track == TrackKind::Audio && !p.codec_config);
  CHECK(audio);
  // The first output is unaffected and still starts at the very first keyframe.
  CHECK(first.packets()[2].pts == MediaTime{});
  h.router.shutdown();
}

OBSUNIX_TEST(router_holds_video_until_both_configs_are_known_then_releases_in_order) {
  Hooked h;
  CollectingSink sink;
  h.router.attach(OutputKind::Recording, sink);
  const auto fx = make_encoded_fixture(30, 30);
  h.router.publish_config(fx[0]);          // video config only
  for (std::size_t i = 2; i < 12; ++i) h.router.publish(fx[i]);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK_EQ(sink.size(), std::size_t{0});   // nothing may precede the audio config
  h.router.publish_config(fx[1]);          // audio config arrives late
  for (std::size_t i = 12; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  const auto got = sink.packets();
  REQUIRE(got.size() > 3);
  CHECK(got[0].codec_config && got[0].track == TrackKind::Video);
  CHECK(got[1].codec_config && got[1].track == TrackKind::Audio);
  CHECK(got[2].keyframe);
  h.router.shutdown();
}

OBSUNIX_TEST(router_a_stalled_output_drops_locally_and_never_delays_the_other) {
  Hooked h(1200);  // tiny queue so the stalled sink overflows quickly
  CollectingSink stalled, healthy;
  stalled.block();
  h.router.attach(OutputKind::Recording, stalled);
  h.router.attach(OutputKind::Streaming, healthy);

  const auto fx = make_encoded_fixture(240, 30);
  feed_configs(h.router, fx);
  std::size_t media_packets = 0;
  for (std::size_t i = 2; i < fx.size(); ++i) {
    h.router.publish(fx[i]);
    ++media_packets;
    // Pace the producer so only the stalled output can overflow.
    CHECK(wait_until([&] { return healthy.size() >= media_packets + 2; }));
  }

  const auto s = h.router.stats(OutputKind::Recording);
  CHECK(s.dropped_packets > 0);
  CHECK(s.resyncs > 0);
  CHECK(s.queued_bytes <= 1200 + 64);  // bounded
  // The healthy output got everything: both configs and every media packet.
  CHECK_EQ(h.router.stats(OutputKind::Streaming).dropped_packets, std::uint64_t{0});
  CHECK_EQ(healthy.size(), media_packets + 2);

  stalled.release();
  h.router.shutdown();
  // After the stall the output resumes on a keyframe, never mid-GOP.
  const auto got = stalled.packets();
  bool saw_media = false;
  bool first_media_is_key = true;
  for (const auto& p : got) {
    if (p.codec_config) continue;
    if (!saw_media && p.track == TrackKind::Video) first_media_is_key = p.keyframe;
    if (p.track == TrackKind::Video) saw_media = true;
  }
  CHECK(first_media_is_key);
}

OBSUNIX_TEST(router_detach_stops_delivery_and_leaves_the_other_output_attached) {
  Hooked h;
  CollectingSink rec, live;
  h.router.attach(OutputKind::Recording, rec);
  h.router.attach(OutputKind::Streaming, live);
  const auto fx = make_encoded_fixture(120, 30);
  feed_configs(h.router, fx);
  std::size_t i = 2;
  for (; i < 40; ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));

  h.router.detach(OutputKind::Recording);
  CHECK(h.router.has_outputs(CanvasId::Horizontal));  // streaming still attached
  const auto frozen = rec.size();
  for (; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  CHECK_EQ(rec.size(), frozen);
  CHECK(live.size() > frozen);
  CHECK(h.router.stats(OutputKind::Streaming).attached);
  CHECK(!h.router.stats(OutputKind::Recording).attached);

  h.router.detach(OutputKind::Streaming);
  CHECK(!h.router.has_outputs());
  h.router.detach(OutputKind::Streaming);  // idempotent
  CHECK(!h.router.has_outputs());
}

OBSUNIX_TEST(router_reattaching_a_kind_replaces_its_sink_and_restarts_at_headers) {
  Hooked h;
  CollectingSink a, b;
  h.router.attach(OutputKind::Recording, a);
  const auto fx = make_encoded_fixture(120, 30);
  feed_configs(h.router, fx);
  std::size_t i = 2;
  for (; i < 20; ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  h.router.attach(OutputKind::Recording, b);  // a second recording
  for (; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  const auto got = b.packets();
  REQUIRE(got.size() > 3);
  CHECK(got[0].codec_config && got[1].codec_config);
  CHECK(got[2].keyframe);
  h.router.shutdown();
}

OBSUNIX_TEST(router_keyframe_requests_and_encoder_resets_stay_on_their_canvas) {
  Hooked h;
  CollectingSink wide, tall;
  h.router.subscribe(CanvasId::Horizontal, wide);
  h.router.subscribe(CanvasId::Vertical, tall);
  const auto fx = make_encoded_fixture(120, 30);
  feed_configs(h.router, fx);
  h.router.publish_config(fx[0], CanvasId::Vertical);
  std::size_t i = 2;
  for (; i < 40; ++i) {
    h.router.publish(fx[i]);
    if (fx[i].track == TrackKind::Video) h.router.publish(fx[i], CanvasId::Vertical);
  }
  CHECK(h.router.drain(std::chrono::seconds(2)));
  CHECK_EQ(wide.size(), tall.size());

  // A late vertical sink asks only the vertical encoder for a keyframe.
  const int wide_requests = h.keyframes_by_canvas[0].load();
  const int tall_requests = h.keyframes_by_canvas[1].load();
  CollectingSink late;
  h.router.subscribe(CanvasId::Vertical, late);
  CHECK_EQ(h.keyframes_by_canvas[0].load(), wide_requests);
  CHECK_EQ(h.keyframes_by_canvas[1].load(), tall_requests + 1);
  h.router.unsubscribe(late);

  // The vertical encoder goes away: its sink gets nothing more, not even audio,
  // while the horizontal one carries on.
  h.router.reset_video(CanvasId::Vertical);
  const auto frozen = tall.size();
  const auto before = wide.size();
  for (; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  CHECK_EQ(tall.size(), frozen);
  CHECK(wide.size() > before);
  h.router.shutdown();
}

OBSUNIX_TEST(router_audio_encoded_ahead_of_the_keyframe_follows_it) {
  Hooked h;
  CollectingSink sink;
  h.router.attach(OutputKind::Recording, sink);
  const auto fx = make_encoded_fixture(60, 30);
  feed_configs(h.router, fx);
  // The audio of the first second is out before the video encoder's first frame.
  const auto in_second_half = [&](const EncodedPacket& p) { return p.pts >= fx.back().pts / 2; };
  std::size_t audio = 0;
  for (std::size_t i = 2; i < fx.size(); ++i) {
    if (fx[i].track == TrackKind::Audio) {
      h.router.publish(fx[i]);
      ++audio;
    }
  }
  // The first keyframe the sink sees is the second one: older audio is dropped.
  std::size_t expected = 0;
  MediaTime keyframe{};
  for (std::size_t i = 2; i < fx.size(); ++i) {
    if (fx[i].track != TrackKind::Video || !fx[i].keyframe || !in_second_half(fx[i])) continue;
    keyframe = fx[i].pts;
    h.router.publish(fx[i]);
    break;
  }
  REQUIRE(keyframe > MediaTime{});
  for (std::size_t i = 2; i < fx.size(); ++i) {
    if (fx[i].track == TrackKind::Audio && fx[i].pts >= keyframe) ++expected;
  }
  CHECK(h.router.drain(std::chrono::seconds(2)));
  const auto got = sink.packets();
  REQUIRE(expected > 0 && expected < audio);
  REQUIRE_EQ(got.size(), expected + 3);  // two configs, the keyframe, then the audio
  CHECK(got[2].keyframe && got[2].pts == keyframe);
  for (std::size_t i = 3; i < got.size(); ++i) {
    CHECK(got[i].track == TrackKind::Audio && got[i].pts >= keyframe);
  }
  h.router.shutdown();
}
