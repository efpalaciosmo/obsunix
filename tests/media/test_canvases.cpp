// The two canvases: independent framing from the same captures, one video
// encoder per canvas, one shared audio encoding.

#include <algorithm>
#include <atomic>
#include <set>
#include <thread>

#include "decode_support.hpp"
#include "engine_rig.hpp"
#include "media_test_support.hpp"
#include "obsunix/core.hpp"
#include "obsunix/media/core_binder.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::media;
using namespace obsunix::media::testing;

namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr std::size_t kH = canvas_index(CanvasId::Horizontal);
constexpr std::size_t kV = canvas_index(CanvasId::Vertical);

// The engine following a real core, with a red screen and a blue camera open.
struct Studio {
  Rig rig;
  obsunix::testing::FakeBackends fakes;
  Core core;
  CoreMediaBinder binder;
  obsunix::testing::HeadlessClient client;

  Studio() : core(opened(fakes).adapters(), fakes.clock), binder(*rig.engine), client(core) {
    core.subscribe(binder);
    client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
    rig.engine->on_video_frame(SourceSlot::Screen, fakes.screen.last_session(), solid(640, 360, kRed));
    client.issue(SelectSource{SourceSlot::Camera, std::string("cam0")});
    rig.engine->on_video_frame(SourceSlot::Camera, fakes.camera.last_session(), solid(640, 360, kBlue));
  }

  static obsunix::testing::FakeBackends& opened(obsunix::testing::FakeBackends& f) {
    f.screen.mode = obsunix::testing::FakeCapture::Mode::Succeed;
    f.camera.mode = obsunix::testing::FakeCapture::Mode::Succeed;
    return f;
  }

  SceneId active() const { return core.snapshot().scene.active; }
};

std::vector<std::byte> bytes_of(const VideoFrame& f) {
  const auto all = f.storage->bytes();
  return {all.begin(), all.end()};
}

VideoFrame take(PreviewMailbox& mailbox) {
  auto f = mailbox.take();
  REQUIRE(f.has_value());
  return *f;
}

Bgra decoded_pixel(const DecodedFrame& f, std::uint32_t x, std::uint32_t y) {
  const auto* p = &f.bgra[(std::size_t{y} * f.width + x) * 4];
  return {p[0], p[1], p[2], p[3]};
}

std::vector<EncodedPacket> media_of(const std::vector<EncodedPacket>& packets, TrackKind track) {
  std::vector<EncodedPacket> out;
  for (const auto& p : packets) {
    if (!p.codec_config && p.track == track) out.push_back(p);
  }
  return out;
}

// The decoded picture shown at media time `when`.
struct Decoded {
  std::vector<DecodedFrame> frames;
  MediaTime first{};

  explicit Decoded(const std::vector<EncodedPacket>& packets) : frames(decode_video(packets)) {
    const auto video = media_of(packets, TrackKind::Video);
    REQUIRE(!video.empty());
    first = video.front().pts;
  }
  const DecodedFrame& at(MediaTime when) const {
    const auto found = std::find_if(frames.begin(), frames.end(),
                                    [&](const DecodedFrame& f) { return first + f.pts >= when; });
    REQUIRE(found != frames.end());
    return *found;
  }
};

void check_continuous(const std::vector<EncodedPacket>& packets, milliseconds shortest, milliseconds longest) {
  for (std::size_t i = 1; i < packets.size(); ++i) {
    const auto gap = packets[i].pts - packets[i - 1].pts;
    CHECK(gap >= shortest && gap <= longest);
  }
}

}  // namespace

OBSUNIX_TEST(canvases_moving_and_hiding_the_camera_on_vertical_leaves_horizontal_unchanged) {
  Studio s;
  s.client.issue(SetLayout{Layout::ScreenWithCameraOverlay});
  CollectingSink wide, tall;
  s.rig.engine->subscribe(CanvasId::Horizontal, wide);
  s.rig.engine->subscribe(CanvasId::Vertical, tall);

  const Point wide_camera = overlay_camera_center({640, 360});
  const Point tall_screen{90, 160}, tall_inset{136, 293}, tall_top{54, 40};

  s.rig.run(seconds(1));  // the preset on both
  const VideoFrame wide_before = take(s.rig.preview);
  const VideoFrame tall_preset = take(s.rig.vertical);
  const MediaTime preset_at = s.rig.origin + milliseconds(500);

  s.client.issue(SetLayer{s.active(), CanvasId::Vertical, SourceSlot::Camera, {0.0f, 0.0f, 0.6f, 0.25f}, true});
  s.rig.run(seconds(1));
  const VideoFrame wide_moved = take(s.rig.preview);
  const VideoFrame tall_moved = take(s.rig.vertical);
  const MediaTime moved_at = s.rig.origin + milliseconds(1500);

  s.client.issue(SetLayer{s.active(), CanvasId::Vertical, SourceSlot::Camera, {0.0f, 0.0f, 0.6f, 0.25f}, false});
  s.rig.run(seconds(1));
  const VideoFrame wide_hidden = take(s.rig.preview);
  const VideoFrame tall_hidden = take(s.rig.vertical);
  const MediaTime hidden_at = s.rig.origin + milliseconds(2500);
  s.rig.engine->stop();

  // Previews.
  CHECK_EQ(wide_before.width, 320u);
  CHECK_EQ(tall_preset.width, 180u);
  CHECK_EQ(tall_preset.height, 320u);
  CHECK(is_color(pixel(wide_before, 160, 90), kRed));
  CHECK(is_color(pixel(wide_before, wide_camera.x, wide_camera.y), kBlue));
  CHECK(is_color(pixel(tall_preset, tall_screen.x, tall_screen.y), kRed));
  CHECK(is_color(pixel(tall_preset, tall_inset.x, tall_inset.y), kBlue));
  CHECK(is_color(pixel(tall_preset, tall_top.x, tall_top.y), 0x000000));  // 16:9 screen letterboxed

  CHECK(is_color(pixel(tall_moved, tall_top.x, tall_top.y), kBlue));
  CHECK(is_color(pixel(tall_moved, tall_inset.x, tall_inset.y), 0x000000));
  CHECK(is_color(pixel(tall_hidden, tall_top.x, tall_top.y), 0x000000));
  CHECK(is_color(pixel(tall_hidden, tall_screen.x, tall_screen.y), kRed));

  CHECK(bytes_of(wide_before) == bytes_of(wide_moved));
  CHECK(bytes_of(wide_before) == bytes_of(wide_hidden));

  // What viewers of each output see.
  const Decoded h(wide.packets());
  const Decoded v(tall.packets());
  REQUIRE(h.frames.size() >= 85);
  REQUIRE(v.frames.size() >= 85);
  CHECK_EQ(h.frames[0].width, 320u);
  CHECK_EQ(v.frames[0].width, 180u);
  CHECK_EQ(v.frames[0].height, 320u);
  for (const MediaTime when : {preset_at, moved_at, hidden_at}) {
    CHECK(is_color(decoded_pixel(h.at(when), 160, 90), kRed, 24));
    CHECK(is_color(decoded_pixel(h.at(when), wide_camera.x, wide_camera.y), kBlue, 24));
    CHECK(is_color(decoded_pixel(v.at(when), tall_screen.x, tall_screen.y), kRed, 24));
  }
  CHECK(is_color(decoded_pixel(v.at(preset_at), tall_inset.x, tall_inset.y), kBlue, 24));
  CHECK(is_color(decoded_pixel(v.at(preset_at), tall_top.x, tall_top.y), 0x000000, 24));
  CHECK(is_color(decoded_pixel(v.at(moved_at), tall_top.x, tall_top.y), kBlue, 24));
  CHECK(is_color(decoded_pixel(v.at(moved_at), tall_inset.x, tall_inset.y), 0x000000, 24));
  CHECK(is_color(decoded_pixel(v.at(hidden_at), tall_top.x, tall_top.y), 0x000000, 24));
  CHECK(is_color(decoded_pixel(v.at(hidden_at), tall_inset.x, tall_inset.y), 0x000000, 24));
}

OBSUNIX_TEST(canvases_switching_the_active_scene_shows_in_the_subscribed_video) {
  Studio s;
  const SceneId starting = s.active();
  s.client.issue(CreateScene{"En directo"});  // appended and selected
  const SceneId live = s.active();
  s.client.issue(SetLayout{Layout::CameraOnly});
  s.client.issue(SelectScene{starting});
  REQUIRE(live != starting);

  CollectingSink wide;
  s.rig.engine->subscribe(CanvasId::Horizontal, wide);
  s.rig.run(seconds(1));
  CHECK(is_color(pixel(take(s.rig.preview), 160, 90), kRed));
  s.client.issue(SelectScene{live});
  s.rig.run(seconds(1));
  CHECK(is_color(pixel(take(s.rig.preview), 160, 90), kBlue));
  CHECK(is_color(pixel(take(s.rig.vertical), 90, 160), kBlue));
  s.client.issue(SelectScene{starting});
  s.rig.run(seconds(1));
  CHECK_EQ(s.rig.engine->stats().canvases[kH].encoder_starts, std::uint64_t{1});
  s.rig.engine->stop();

  const Decoded h(wide.packets());
  CHECK(is_color(decoded_pixel(h.at(s.rig.origin + milliseconds(500)), 160, 90), kRed, 24));
  CHECK(is_color(decoded_pixel(h.at(s.rig.origin + milliseconds(1500)), 160, 90), kBlue, 24));
  CHECK(is_color(decoded_pixel(h.at(s.rig.origin + milliseconds(2500)), 160, 90), kRed, 24));
}

OBSUNIX_TEST(canvases_have_their_own_video_encoder_and_share_one_audio_encoding) {
  MediaConfig cfg = test_config();
  cfg.keyframe_interval_frames = 600;  // 20 s: every other keyframe was asked for
  Rig rig(cfg);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  CollectingSink wide, tall, tall_again;

  rig.engine->subscribe(CanvasId::Horizontal, wide);
  rig.run(seconds(1));
  CHECK(rig.engine->stats().canvases[kH].encoder_running);
  CHECK(!rig.engine->stats().canvases[kV].encoder_running);

  const MediaTime tall_at = rig.clock.now();
  rig.engine->subscribe(CanvasId::Vertical, tall);
  rig.run(seconds(1));
  CHECK(rig.engine->stats().canvases[kV].encoder_running);
  // Offline rendering outruns the encoders; let them catch up before leaving.
  CHECK(wait_until([&] { return media_of(tall.packets(), TrackKind::Audio).size() > 20; }));

  rig.engine->unsubscribe(tall);
  const auto tall_count = tall.size();
  rig.run(milliseconds(500));
  CHECK(!rig.engine->stats().canvases[kV].encoder_running);
  CHECK(rig.engine->stats().canvases[kH].encoder_running);
  CHECK_EQ(tall.size(), tall_count);

  rig.engine->subscribe(CanvasId::Vertical, tall_again);
  rig.run(seconds(1));
  const MediaStats stats = rig.engine->stats();
  CHECK_EQ(stats.canvases[kH].encoder_starts, std::uint64_t{1});
  CHECK_EQ(stats.canvases[kV].encoder_starts, std::uint64_t{2});
  rig.engine->stop();

  // The horizontal output never noticed: one keyframe, no gap in either track.
  const auto wide_video = media_of(wide.packets(), TrackKind::Video);
  const auto wide_audio = media_of(wide.packets(), TrackKind::Audio);
  CHECK(wide_video.size() >= 103 && wide_video.size() <= 107);  // 3.5 s
  CHECK_EQ(std::count_if(wide_video.begin(), wide_video.end(), [](const auto& p) { return p.keyframe; }), 1);
  check_continuous(wide_video, milliseconds(32), milliseconds(35));
  check_continuous(wide_audio, milliseconds(20), milliseconds(23));

  // Each vertical subscription starts with its headers and a prompt keyframe.
  std::set<const void*> wide_audio_data;
  for (const auto& p : wide_audio) wide_audio_data.insert(p.data.get());
  for (const CollectingSink* sink : {&tall, &tall_again}) {
    const auto got = sink->packets();
    REQUIRE(got.size() > 10);
    CHECK(got[0].codec_config && got[0].track == TrackKind::Video);
    CHECK(got[1].codec_config && got[1].track == TrackKind::Audio);
    CHECK(got[2].track == TrackKind::Video && got[2].keyframe);
    // The same audio packets as the horizontal sink, not a second encoding.
    const auto audio = media_of(got, TrackKind::Audio);
    REQUIRE(audio.size() > 20);
    for (const auto& p : audio) CHECK(wide_audio_data.contains(p.data.get()));
    // Sound starts with the picture, although another pipeline encodes it.
    CHECK(audio.front().pts - media_of(got, TrackKind::Video).front().pts < milliseconds(60));
    CHECK_EQ(decode_video(got).front().height, 320u);
  }
  const auto first_tall = media_of(tall.packets(), TrackKind::Video).front().pts;
  CHECK(first_tall >= tall_at - milliseconds(40) && first_tall <= tall_at + milliseconds(100));
}

OBSUNIX_TEST(canvases_a_vertical_subscriber_alone_runs_only_the_vertical_encoder) {
  Rig rig(test_config(), false);  // no vertical preview: encoding alone composes it
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  CollectingSink tall;
  rig.engine->subscribe(CanvasId::Vertical, tall);
  rig.run(seconds(1));
  const MediaStats stats = rig.engine->stats();
  CHECK(stats.canvases[kV].encoder_running);
  CHECK_EQ(stats.canvases[kH].encoder_starts, std::uint64_t{0});
  CHECK_EQ(stats.canvases[kH].video_packets, std::uint64_t{0});
  rig.engine->unsubscribe(tall);
  rig.run(milliseconds(100));
  CHECK(!rig.engine->stats().encoder_running);
  const Decoded v(tall.packets());
  CHECK(is_color(decoded_pixel(v.frames.at(5), 90, 160), kRed, 24));
}

OBSUNIX_TEST(canvases_nobody_watches_or_encodes_are_not_composed) {
  std::uint32_t shade = 0;
  auto feed = [&](Rig& rig) {  // a new screen picture on every step
    return [&] { rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(64, 36, ++shade % 200)); };
  };
  {
    Rig rig(test_config(), false);  // no vertical preview and no vertical sink
    rig.run(seconds(1), feed(rig));
    CHECK_EQ(rig.engine->stats().canvases[kV].compositions, std::uint64_t{0});
    CHECK(rig.engine->stats().canvases[kH].compositions >= 28);
  }
  Rig rig;
  rig.engine->set_layout(Layout::ScreenWithCameraOverlay);
  rig.engine->on_video_frame(SourceSlot::Camera, kCameraSession, solid(640, 360, kBlue));
  // Both mailboxes exist but nothing takes them: after a grace period, no work.
  rig.run(seconds(3), feed(rig));
  const auto idle = rig.engine->stats();
  CHECK(idle.canvases[kH].compositions >= 55 && idle.canvases[kH].compositions <= 65);
  rig.run(seconds(1), feed(rig));
  CHECK_EQ(rig.engine->stats().canvases[kH].compositions, idle.canvases[kH].compositions);
  CHECK_EQ(rig.engine->stats().canvases[kV].compositions, idle.canvases[kV].compositions);

  // A change of layers still reaches the idle preview: a removed source does not linger.
  const Point camera = overlay_camera_center({640, 360});
  rig.engine->clear_source(SourceSlot::Camera, kCameraSession);
  rig.run(milliseconds(100));
  CHECK(!is_color(pixel(take(rig.preview), camera.x, camera.y), kBlue, 40));

  // The UI starts taking the horizontal preview again: it is composed again, and
  // the vertical one still is not.
  const auto before = rig.engine->stats();
  rig.run(seconds(1), [&] {
    feed(rig)();
    rig.preview.take();
  });
  const auto after = rig.engine->stats();
  CHECK(after.canvases[kH].compositions >= before.canvases[kH].compositions + 25);
  CHECK_EQ(after.canvases[kV].compositions, before.canvases[kV].compositions);

  // Encoding the unwatched vertical canvas composes it from the current frames.
  CollectingSink tall;
  rig.engine->subscribe(CanvasId::Vertical, tall);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kGreen));
  rig.run(seconds(1));
  rig.engine->stop();
  CHECK(is_color(pixel(take(rig.vertical), 90, 160), kGreen));
  const Decoded v(tall.packets());
  CHECK(is_color(decoded_pixel(v.frames.at(0), 90, 160), kGreen, 24));
}

OBSUNIX_TEST(fast_video_clocks_suspend_unwatched_previews_after_two_seconds) {
  for (auto fps : {60u, 120u}) {
    auto cfg = test_config();
    cfg.fps = fps;
    Rig rig(cfg, false);
    auto feed = [&] {
      rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(320, 180, kRed));
    };
    rig.run(milliseconds(2200), feed);
    const auto idle = rig.engine->stats().compositions;
    CHECK(idle >= 59 && idle <= 62);
    rig.run(milliseconds(500), feed);
    CHECK_EQ(rig.engine->stats().compositions, idle);
    rig.preview.take();
    rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(320, 180, kGreen));
    rig.run(milliseconds(100));
    CHECK(is_color(pixel(take(rig.preview), 160, 90), kGreen));
  }
}

OBSUNIX_TEST(canvases_a_hidden_source_does_not_cause_recomposition) {
  Rig rig;  // ScreenOnly: the camera is hidden on both canvases
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(seconds(1), [&] {
    rig.engine->on_video_frame(SourceSlot::Camera, kCameraSession, solid(64, 36, kBlue));
    rig.preview.take();
    rig.vertical.take();
  });
  CHECK_EQ(rig.engine->stats().canvases[kH].compositions, std::uint64_t{1});
  CHECK_EQ(rig.engine->stats().canvases[kV].compositions, std::uint64_t{1});
}

OBSUNIX_TEST(canvases_without_encoders_report_the_fault_once) {
  MediaConfig cfg = test_config();
  cfg.audio_encoder = "no-such-aac-encoder";
  Rig rig(cfg);
  std::atomic<int> faults{0};
  rig.engine->set_fault_handler([&](const Reason&, auto) { ++faults; });
  CollectingSink wide, tall;
  rig.engine->subscribe(CanvasId::Horizontal, wide);
  rig.engine->subscribe(CanvasId::Vertical, tall);
  rig.run(milliseconds(200));
  CHECK_EQ(faults.load(), 1);
  CHECK(!rig.engine->stats().encoder_running);
  CHECK_EQ(wide.size() + tall.size(), std::size_t{0});
  CHECK(rig.vertical.take().has_value());
}

OBSUNIX_TEST(canvases_run_together_on_the_engine_thread_with_aligned_timestamps) {
  SteadyClock clock;
  PreviewMailbox preview, vertical;
  MediaConfig cfg = test_config();
  cfg.run_thread = true;  // real time: leaky video queues, two encoders
  auto made = MediaEngine::create(cfg, clock, preview, &vertical);
  REQUIRE(made.has_value());
  auto& engine = **made;
  engine.start();
  engine.on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  CollectingSink wide, tall;
  engine.subscribe(CanvasId::Horizontal, wide);
  const MediaTime subscribed = clock.now();
  std::this_thread::sleep_for(milliseconds(500));
  engine.subscribe(CanvasId::Vertical, tall);
  const MediaTime joined = clock.now();
  std::this_thread::sleep_for(milliseconds(1000));
  const MediaTime stopping = clock.now();
  engine.stop();

  // Packet times are media-clock times for both encoders, whenever they started.
  const auto check = [&](const CollectingSink& sink, MediaTime from) {
    const auto video = media_of(sink.packets(), TrackKind::Video);
    const auto audio = media_of(sink.packets(), TrackKind::Audio);
    REQUIRE(!video.empty());
    REQUIRE(!audio.empty());
    CHECK(video.front().keyframe);
    CHECK(video.front().pts >= from - milliseconds(50) && video.front().pts <= from + milliseconds(250));
    CHECK(video.back().pts >= stopping - milliseconds(150) && video.back().pts <= stopping + milliseconds(50));
    CHECK(audio.front().pts >= video.front().pts);
    CHECK(audio.front().pts <= video.front().pts + milliseconds(100));
    check_continuous(audio, milliseconds(20), milliseconds(23));
  };
  check(wide, subscribed);
  check(tall, joined);
}

// Demand is whatever the router holds when the engine looks, so a last
// unsubscribe on one thread and a first subscribe on another cannot leave a sink
// without an encoder.
OBSUNIX_TEST(canvases_sinks_coming_and_going_on_other_threads_never_strand_a_subscriber) {
  SteadyClock clock;
  PreviewMailbox preview;
  MediaConfig cfg = test_config();
  cfg.run_thread = true;
  auto made = MediaEngine::create(cfg, clock, preview);
  REQUIRE(made.has_value());
  auto& engine = **made;
  engine.start();
  engine.on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));

  for (int round = 0; round < 6; ++round) {
    const CanvasId canvas = round % 2 ? CanvasId::Vertical : CanvasId::Horizontal;
    CollectingSink recording, session;
    engine.attach(OutputKind::Recording, recording);
    // Recording stops while a streaming session starts, and the session itself
    // reconnects a few times, with the engine thread ticking throughout.
    std::thread stopper([&] {
      std::this_thread::sleep_for(milliseconds(5 * round));
      engine.detach(OutputKind::Recording);
    });
    std::thread starter([&] {
      for (int i = 0; i < 5; ++i) {
        engine.subscribe(canvas, session);
        std::this_thread::sleep_for(milliseconds(3 * round + i));
        engine.unsubscribe(session);
        std::this_thread::sleep_for(milliseconds(i * 7));
      }
      engine.subscribe(canvas, session);
    });
    stopper.join();
    starter.join();
    const auto joined = session.size();
    // New media, including a keyframe, reaches the one remaining subscriber.
    CHECK(wait_until([&] { return media_of(session.packets(), TrackKind::Video).size() > 5; }));
    CHECK(wait_until([&] { return session.size() > joined + 10; }));
    const auto video = media_of(session.packets(), TrackKind::Video);
    REQUIRE(!video.empty());
    CHECK(video.front().keyframe);
    CHECK(!decode_video(session.packets()).empty());
    engine.unsubscribe(session);
  }
  CHECK(wait_until([&] { return !engine.stats().encoder_running; }));
  engine.stop();
}

OBSUNIX_TEST(canvases_new_video_settings_change_size_and_rate_of_the_next_output) {
  Rig rig;
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  CollectingSink before;
  rig.engine->subscribe(CanvasId::Horizontal, before);
  rig.run(seconds(1));
  rig.engine->unsubscribe(before);
  rig.run(milliseconds(100));

  REQUIRE(rig.engine->set_video(640, 360, 60, 2000).has_value());
  CHECK(!rig.engine->set_video(641, 360, 60, 2000).has_value());  // odd width

  CollectingSink after;
  rig.engine->subscribe(CanvasId::Horizontal, after);
  std::uint64_t previews = 0;
  rig.run(seconds(1), [&] {
    if (rig.preview.take()) ++previews;
  });
  rig.engine->unsubscribe(after);

  const auto video = media_of(after.packets(), TrackKind::Video);
  CHECK(video.size() >= 55 && video.size() <= 62);
  check_continuous(video, milliseconds(16), milliseconds(17));
  CHECK(previews >= 28 && previews <= 32);  // shown at 30 although encoded at 60
  const Decoded decoded(after.packets());
  CHECK_EQ(decoded.frames.front().width, 640u);
  CHECK_EQ(decoded.frames.front().height, 360u);
  CHECK(decode_video(before.packets()).front().width == 320u);
  CHECK(video.front().pts > media_of(before.packets(), TrackKind::Video).back().pts);
}
