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
  std::atomic<int> demand_true{0}, demand_false{0}, keyframe_requests{0};
  PacketRouter router;
  explicit Hooked(std::size_t limit = 1 << 20)
      : router(limit, {[this](bool d) { (d ? demand_true : demand_false)++; },
                       [this] { ++keyframe_requests; }}) {}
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
  CHECK_EQ(h.demand_true.load(), 1);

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
  CHECK_EQ(h.demand_false.load(), 1);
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
  CHECK_EQ(h.demand_true.load(), 1);          // not the first output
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
  CHECK_EQ(h.demand_false.load(), 0);  // streaming still attached
  const auto frozen = rec.size();
  for (; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  CHECK_EQ(rec.size(), frozen);
  CHECK(live.size() > frozen);
  CHECK(h.router.stats(OutputKind::Streaming).attached);
  CHECK(!h.router.stats(OutputKind::Recording).attached);

  h.router.detach(OutputKind::Streaming);
  CHECK_EQ(h.demand_false.load(), 1);
  h.router.detach(OutputKind::Streaming);  // idempotent
  CHECK_EQ(h.demand_false.load(), 1);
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
  CHECK_EQ(h.demand_true.load(), 2);          // detach(a) emptied it, attach(b) refilled it
  for (; i < fx.size(); ++i) h.router.publish(fx[i]);
  CHECK(h.router.drain(std::chrono::seconds(2)));
  const auto got = b.packets();
  REQUIRE(got.size() > 3);
  CHECK(got[0].codec_config && got[1].codec_config);
  CHECK(got[2].keyframe);
  h.router.shutdown();
}
