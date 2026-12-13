#include <atomic>
#include <cmath>
#include <cstdlib>
#include <random>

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
using obsunix::testing::ManualClock;
using obsunix::testing::make_test_video_frame;

namespace {
using std::chrono::milliseconds;
using std::chrono::seconds;
}  // namespace

OBSUNIX_TEST(engine_reports_which_encoders_it_selected) {
  Rig rig;
  const auto summary = rig.engine->encoder_summary();
  REQUIRE(summary.has_value());
  std::printf("    encoders: %s\n", summary->c_str());
  CHECK(summary->find("(software)") != std::string::npos);
}

OBSUNIX_TEST(engine_rejects_unusable_configurations) {
  ManualClock clock;
  PreviewMailbox pv;
  MediaConfig odd = test_config();
  odd.width = 321;
  CHECK(!MediaEngine::create(odd, clock, pv).has_value());
  MediaConfig zero = test_config();
  zero.fps = 0;
  CHECK(!MediaEngine::create(zero, clock, pv).has_value());
}

OBSUNIX_TEST(engine_a_missing_encoder_is_reported_and_the_preview_still_works) {
  MediaConfig cfg = test_config();
  cfg.video_encoder = "no-such-h264-encoder";
  Rig rig(cfg);
  CHECK(!rig.engine->encoder_summary().has_value());
  CHECK(rig.engine->encoder_summary().error().kind == ErrorKind::Unavailable);

  std::atomic<int> faults{0};
  Reason reason;
  rig.engine->set_fault_handler([&](const Reason& r, auto) { reason = r; ++faults; });
  CollectingSink sink;
  rig.engine->attach(OutputKind::Recording, sink);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(milliseconds(100));
  CHECK_EQ(faults.load(), 1);
  CHECK(reason.kind == ErrorKind::Unavailable);
  CHECK(rig.preview.take().has_value());  // preview is unaffected
  CHECK_EQ(sink.size(), std::size_t{0});
}

OBSUNIX_TEST(engine_preview_follows_layout_and_source_availability) {
  Rig rig;
  auto newest = [&] {
    std::optional<VideoFrame> f = rig.preview.take();
    REQUIRE(f.has_value());
    return *f;
  };
  const Point pip_center = overlay_camera_center({640, 480});

  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.engine->on_video_frame(SourceSlot::Camera, kCameraSession, solid(640, 480, kBlue));

  rig.engine->set_layout(Layout::ScreenOnly);
  rig.run(milliseconds(100));
  VideoFrame f = newest();
  CHECK_EQ(f.width, 320u);
  CHECK(is_color(pixel(f, 160, 90), kRed));
  CHECK(is_color(pixel(f, pip_center.x, pip_center.y), kRed));  // camera not shown

  rig.engine->set_layout(Layout::ScreenWithCameraOverlay);
  rig.run(milliseconds(100));
  f = newest();
  CHECK(is_color(pixel(f, 160, 90), kRed));
  CHECK(is_color(pixel(f, pip_center.x, pip_center.y), kBlue));

  rig.engine->set_layout(Layout::CameraOnly);
  rig.run(milliseconds(100));
  f = newest();
  CHECK(is_color(pixel(f, 160, 90), kBlue));
  CHECK(is_color(pixel(f, 2, 2), 0x000000));  // 4:3 camera is pillarboxed

  // The camera goes away: camera-only goes blank, the overlay layout keeps the screen.
  rig.engine->clear_source(SourceSlot::Camera, kCameraSession);
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(newest(), 160, 90), 0x000000));
  rig.engine->set_layout(Layout::ScreenWithCameraOverlay);
  rig.run(milliseconds(100));
  f = newest();
  CHECK(is_color(pixel(f, pip_center.x, pip_center.y), kRed));
  CHECK(is_color(pixel(f, 160, 90), kRed));

  // The screen goes away too: nothing is available, so the frame is blank.
  rig.engine->clear_source(SourceSlot::Screen, kScreenSession);
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(newest(), 160, 90), 0x000000));
}

OBSUNIX_TEST(engine_preview_frames_follow_the_media_clock) {
  Rig rig;
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  std::vector<MediaTime> pts;
  rig.run(seconds(1), [&] {
    if (auto f = rig.preview.take()) pts.push_back(f->pts);
  });
  REQUIRE(pts.size() >= 25);
  for (std::size_t i = 1; i < pts.size(); ++i) {
    const auto gap = pts[i] - pts[i - 1];
    CHECK(gap >= milliseconds(33) && gap <= milliseconds(34) * 3);  // 30 fps, some skipped by the taker
  }
  CHECK(pts.front() >= rig.origin);
  CHECK(!rig.engine->stats().encoder_running);  // previewing alone does not encode
}

OBSUNIX_TEST(engine_replaced_sessions_do_not_overwrite_the_current_picture) {
  Rig rig;
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(milliseconds(50));
  rig.engine->activate_source(SourceSlot::Screen, SessionId{21});  // replacement became current
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kGreen));  // late frame
  rig.run(milliseconds(100));
  // Until the new session delivers, the last picture stays.
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), kRed));
  CHECK(rig.engine->stats().source_frames_rejected >= 1);
  rig.engine->on_video_frame(SourceSlot::Screen, SessionId{21}, solid(640, 360, kBlue));
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), kBlue));

  // After the source ends, frames of the ended session are not adopted again.
  rig.engine->clear_source(SourceSlot::Screen, SessionId{21});
  rig.engine->on_video_frame(SourceSlot::Screen, SessionId{21}, solid(640, 360, kBlue));
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), 0x000000));
  // A frame with a malformed plane layout is refused.
  VideoFrame bad = solid(640, 360, kRed);
  bad.planes[0].stride = 100;
  rig.engine->on_video_frame(SourceSlot::Screen, SessionId{22}, bad);
  rig.run(milliseconds(50));
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), 0x000000));
}

OBSUNIX_TEST(engine_skips_ahead_after_a_long_stall_and_keeps_the_timeline) {
  Rig rig;
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(milliseconds(100));
  rig.clock.advance(seconds(5));  // the process was suspended
  rig.engine->advance_to(rig.clock.now());
  const auto stats = rig.engine->stats();
  CHECK(stats.frames_skipped > 100);
  const auto f = rig.preview.take();
  REQUIRE(f.has_value());
  CHECK(f->pts > rig.origin + seconds(5) - milliseconds(100));  // right at "now", not 5 s behind
  rig.run(milliseconds(100));
  CHECK(rig.preview.take().has_value());
}

OBSUNIX_TEST(engine_slow_preview_does_not_disturb_the_encoded_timeline) {
  Rig rig;
  CollectingSink sink;
  rig.engine->attach(OutputKind::Streaming, sink);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(seconds(3));  // the UI never takes a frame
  rig.engine->stop();   // drains the encoder into the sink

  const auto stats = rig.engine->stats();
  CHECK(stats.preview_frames_dropped >= 85);  // newest wins; older frames were replaced
  const auto got = sink.packets();
  std::vector<MediaTime> video, audio;
  for (const auto& p : got) {
    if (p.codec_config) continue;
    (p.track == TrackKind::Video ? video : audio).push_back(p.pts);
  }
  CHECK(video.size() >= 88 && video.size() <= 92);  // every frame of 3 s at 30 fps
  CHECK(audio.size() >= 130);                        // ~1 AAC frame per 21.3 ms
  for (std::size_t i = 1; i < video.size(); ++i) {
    const auto gap = video[i] - video[i - 1];
    CHECK(gap >= milliseconds(32) && gap <= milliseconds(35));
  }
  for (std::size_t i = 1; i < audio.size(); ++i) {
    const auto gap = audio[i] - audio[i - 1];
    CHECK(gap >= milliseconds(20) && gap <= milliseconds(23));
  }
}

OBSUNIX_TEST(engine_produces_a_decodable_stream_with_layout_and_mute_changes) {
  Rig rig;
  CollectingSink sink;
  rig.engine->attach(OutputKind::Recording, sink);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.engine->on_video_frame(SourceSlot::Camera, kCameraSession, solid(640, 480, kGreen));

  rig.engine->set_layout(Layout::ScreenWithCameraOverlay);
  rig.run(milliseconds(1500));
  rig.engine->set_layout(Layout::CameraOnly);  // picture-in-picture -> camera only
  rig.run(milliseconds(500));
  rig.engine->set_mic_settings({.gain = 1.0f, .muted = true});  // mute at 2.0 s
  rig.run(milliseconds(1000));
  rig.engine->stop();

  const auto packets = sink.packets();
  REQUIRE(packets.size() > 100);

  // Headers first, then a keyframe; the first timestamps are on the media timeline.
  CHECK(packets[0].codec_config && packets[0].track == TrackKind::Video && packets[0].codec == Codec::H264);
  CHECK(packets[1].codec_config && packets[1].track == TrackKind::Audio && packets[1].codec == Codec::Aac);
  CHECK(packets[0].data && packets[0].data->size() > 6 && (*packets[0].data)[0] == std::byte{1});  // avcC
  CHECK(packets[2].track == TrackKind::Video && packets[2].keyframe);
  CHECK(packets[2].pts >= rig.origin);
  CHECK(packets[2].pts < rig.origin + milliseconds(100));
  for (std::size_t i = 2; i < packets.size(); ++i) CHECK(packets[i].pts >= packets[2].pts);

  // What a player sees.
  const auto frames = decode_video(packets);
  REQUIRE(frames.size() >= 80);
  const auto& first = frames[10];  // overlay: red screen with a green camera inset
  CHECK_EQ(first.width, 320u);
  auto px = [](const DecodedFrame& f, int x, int y) {
    const auto* p = &f.bgra[(std::size_t(y) * f.width + x) * 4];
    return Bgra{p[0], p[1], p[2], p[3]};
  };
  CHECK(is_color(px(first, 120, 60), kRed, 24));
  CHECK(is_color(px(first, 274, 151), kGreen, 24));   // inset, bottom right
  const auto& last = frames[frames.size() - 3];       // camera only, after the layout switch
  CHECK(is_color(px(last, 160, 90), kGreen, 24));
  CHECK(is_color(px(last, 10, 90), 0x000000, 24));    // screen gone; pillarbox of the 4:3 camera

  // What a listener hears: the tone, then silence after the mute.
  const auto audio = decode_audio(packets);
  REQUIRE(audio.samples.size() > 48000);
  const double speaking = audio.rms(0.4, 1.8);
  const double muted = audio.rms(2.3, 2.9);
  std::printf("    audio rms: speaking %.3f, muted %.4f\n", speaking, muted);
  CHECK(speaking > 0.28 && speaking < 0.42);  // 0.5 / sqrt(2) = 0.354
  CHECK(muted < 0.01);
}

OBSUNIX_TEST(engine_a_late_output_gets_headers_and_a_keyframe_without_waiting_for_the_next_gop) {
  MediaConfig cfg = test_config();
  cfg.keyframe_interval_frames = 150;  // 5 s: a periodic keyframe cannot explain the result
  Rig rig(cfg);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(seconds(1));  // preview running, nothing attached
  CHECK(!rig.engine->stats().encoder_running);
  CHECK(rig.preview.take().has_value());

  CollectingSink recording;
  rig.engine->attach(OutputKind::Recording, recording);
  rig.run(seconds(1));
  const MediaTime second_attach_at = rig.clock.now();

  CollectingSink streaming;
  rig.engine->attach(OutputKind::Streaming, streaming);  // mid-GOP
  rig.run(seconds(1));
  rig.engine->stop();

  for (auto* sink : {&recording, &streaming}) {
    const auto got = sink->packets();
    REQUIRE(got.size() > 10);
    CHECK(got[0].codec_config && got[0].track == TrackKind::Video);
    CHECK(got[1].codec_config && got[1].track == TrackKind::Audio);
    CHECK(got[2].track == TrackKind::Video && got[2].keyframe);
    for (std::size_t i = 2; i < got.size(); ++i) CHECK(got[i].pts >= got[2].pts);
  }
  // The second output started on a keyframe produced after it attached.
  const auto got = streaming.packets();
  // The keyframe comes from the request, not from the 5 s GOP: it is within the
  // encoder's queue of the attach (the offline encoder runs a few frames behind
  // the driver) and nowhere near the next periodic keyframe.
  CHECK(got[2].pts >= second_attach_at - milliseconds(300));
  CHECK(got[2].pts <= second_attach_at + milliseconds(500));
  // The first output sees the extra keyframe too (an output cannot ask for its own).
  int keys = 0;
  for (const auto& p : recording.packets()) keys += (p.track == TrackKind::Video && p.keyframe) ? 1 : 0;
  CHECK(keys >= 2);
}

OBSUNIX_TEST(engine_a_stalled_output_does_not_stop_the_other_and_resumes_at_a_keyframe) {
  MediaConfig cfg = test_config();
  cfg.output_queue_limit_bytes = 40 * 1024;
  cfg.video_bitrate_kbps = 4000;
  cfg.keyframe_interval_frames = 30;
  Rig rig(cfg);
  CollectingSink recording, streaming;
  streaming.block();  // the network is stuck
  rig.engine->attach(OutputKind::Streaming, streaming);
  rig.engine->attach(OutputKind::Recording, recording);

  // Moving content so the packets are not tiny.
  rig.run(seconds(3), [&] {
    auto f = make_test_video_frame(640, 360, PixelFormat::Bgra8, 0xFF000000u | (rand() & 0xFFFFFF), MediaTime{});
    rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, f);
  });
  const auto mid = rig.engine->stats();
  CHECK(mid.streaming.dropped_packets > 0);
  CHECK(mid.streaming.resyncs > 0);
  CHECK(mid.streaming.queued_bytes <= 40 * 1024 + 64 * 1024);
  CHECK_EQ(mid.recording.dropped_packets, std::uint64_t{0});

  streaming.release();
  rig.run(seconds(1));
  rig.engine->stop();

  // The recording is complete and decodable; the stream resumed on a keyframe.
  const auto rec = recording.packets();
  CHECK(decode_video(rec).size() >= 110);
  bool first_media = true;
  for (const auto& p : streaming.packets()) {
    if (p.codec_config || p.track != TrackKind::Video) continue;
    if (first_media) CHECK(p.keyframe);
    first_media = false;
  }
}

OBSUNIX_TEST(engine_stopping_one_output_leaves_the_other_running) {
  Rig rig;
  CollectingSink recording, streaming;
  rig.engine->attach(OutputKind::Recording, recording);
  rig.engine->attach(OutputKind::Streaming, streaming);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.run(seconds(1));
  rig.engine->detach(OutputKind::Recording);
  const auto frozen = recording.size();
  rig.run(seconds(1));
  CHECK(rig.engine->stats().encoder_running);
  rig.engine->detach(OutputKind::Streaming);
  rig.run(milliseconds(100));  // last output gone: encoding stops
  CHECK(!rig.engine->stats().encoder_running);
  CHECK_EQ(recording.size(), frozen);
  CHECK(streaming.size() > frozen);
  // A new output after a full stop starts cleanly.
  CollectingSink again;
  rig.engine->attach(OutputKind::Recording, again);
  rig.run(milliseconds(500));
  rig.engine->stop();
  const auto got = again.packets();
  REQUIRE(got.size() > 5);
  CHECK(got[0].codec_config && got[1].codec_config && got[2].keyframe);
}

OBSUNIX_TEST(engine_runs_on_its_own_thread_against_the_steady_clock) {
  SteadyClock clock;
  PreviewMailbox preview;
  MediaConfig cfg = test_config();
  cfg.run_thread = true;
  auto made = MediaEngine::create(cfg, clock, preview);
  REQUIRE(made.has_value());
  auto& engine = *made;
  engine->start();
  CollectingSink sink;
  engine->attach(OutputKind::Recording, sink);
  engine->activate_source(SourceSlot::Screen, kScreenSession);
  engine->activate_source(SourceSlot::Microphone, kMicSession);

  // Real producers: a 30 fps screen and a 10 ms microphone, for two seconds.
  std::uint64_t mic_frames = 0;
  std::size_t previews = 0;
  auto next = std::chrono::steady_clock::now();
  const auto end = next + seconds(2);
  int tick = 0;
  while (next < end) {
    std::this_thread::sleep_until(next);
    auto s = std::make_shared<std::vector<float>>();
    for (int i = 0; i < 480; ++i) {
      const float v = 0.5f * static_cast<float>(std::sin(2 * 3.14159265358979 * 440.0 * double(mic_frames++) / 48000.0));
      s->push_back(v);
      s->push_back(v);
    }
    AudioBlock b;
    b.frame_count = 480;
    b.samples = s;
    engine->on_audio_block(SourceSlot::Microphone, kMicSession, b);
    if (tick++ % 3 == 0) engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
    if (preview.take()) ++previews;
    next += milliseconds(10);
  }
  engine->stop();

  CHECK(previews >= 50 && previews <= 66);  // one new preview per 33 ms
  const auto got = sink.packets();
  REQUIRE(got.size() > 50);
  CHECK(got[0].codec_config && got[1].codec_config && got[2].keyframe);
  MediaTime video_end{}, audio_end{};
  for (const auto& p : got) {
    if (p.codec_config) continue;
    (p.track == TrackKind::Video ? video_end : audio_end) = std::max(p.track == TrackKind::Video ? video_end : audio_end, p.pts);
  }
  // Both tracks cover the same two seconds, within one audio frame and a few video frames.
  CHECK(video_end - got[2].pts > milliseconds(1800));
  CHECK(video_end - audio_end < milliseconds(120) && audio_end - video_end < milliseconds(120));
  const auto frames = decode_video(got);
  CHECK(frames.size() >= 55 && frames.size() <= 62);
  CHECK(decode_audio(got).rms(0.3, 1.6) > 0.28);
}

// ---- following the core's state -------------------------------------------

OBSUNIX_TEST(binder_applies_scene_and_source_state_from_the_core) {
  Rig rig;
  obsunix::testing::FakeBackends fakes;
  fakes.screen.mode = obsunix::testing::FakeCapture::Mode::Succeed;
  fakes.camera.mode = obsunix::testing::FakeCapture::Mode::Succeed;
  Core core(fakes.adapters(), fakes.clock);
  CoreMediaBinder binder(*rig.engine);
  core.subscribe(binder);
  obsunix::testing::HeadlessClient client(core);

  // Scene settings follow SetLayout / SetMicGain / SetMicMuted.
  client.issue(SetLayout{Layout::ScreenWithCameraOverlay});
  client.issue(SetMicGain{2.0f});
  client.issue(SetMicMuted{true});
  client.issue(SetMicNoiseSuppression{true});
  CHECK(rig.engine->stats().layout == Layout::ScreenWithCameraOverlay);
  CHECK(rig.engine->stats().mic == (MicSettings{.gain = 2.0f, .muted = true, .noise_suppression = true}));

  // The screen opens: frames of that session appear in the preview.
  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const SessionId screen1 = fakes.screen.last_session();
  rig.engine->on_video_frame(SourceSlot::Screen, screen1, solid(640, 360, kRed));
  client.issue(SelectSource{SourceSlot::Camera, std::string("cam0")});
  const SessionId camera1 = fakes.camera.last_session();
  rig.engine->on_video_frame(SourceSlot::Camera, camera1, solid(640, 480, kBlue));
  rig.run(milliseconds(100));
  const Point pip = overlay_camera_center({640, 480});
  auto f = rig.preview.take();
  REQUIRE(f.has_value());
  CHECK(is_color(pixel(*f, 160, 90), kRed));
  CHECK(is_color(pixel(*f, pip.x, pip.y), kBlue));

  // A replacement is pending: the current screen keeps showing, and a stray
  // frame from the not-yet-current session is not used.
  fakes.screen.mode = obsunix::testing::FakeCapture::Mode::Manual;
  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  const SessionId screen2 = fakes.screen.last_session();
  rig.engine->on_video_frame(SourceSlot::Screen, screen1, solid(640, 360, kRed));
  rig.engine->on_video_frame(SourceSlot::Screen, screen2, solid(640, 360, kGreen));
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), kRed));

  // The replacement opens: its frames take over and the old session's are refused.
  SourceDescriptor d;
  d.slot = SourceSlot::Screen;
  d.device_id = "portal:2";
  fakes.screen.complete_open(screen2, d);
  client.pump();
  rig.engine->on_video_frame(SourceSlot::Screen, screen2, solid(640, 360, kGreen));
  rig.engine->on_video_frame(SourceSlot::Screen, screen1, solid(640, 360, kRed));
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), kGreen));

  // The window closes: the screen goes away, the camera stays.
  fakes.screen.lose(screen2, {ErrorKind::InputLost, "Window closed"});
  client.pump();
  rig.engine->on_video_frame(SourceSlot::Screen, screen2, solid(640, 360, kGreen));  // late frame
  rig.run(milliseconds(100));
  f = rig.preview.take();
  REQUIRE(f.has_value());
  CHECK(is_color(pixel(*f, pip.x, pip.y), kBlue));  // the camera stays in its inset
  CHECK(is_color(pixel(*f, 160, 90), 0x000000));    // and nothing takes the screen's place

  // Removing the camera too leaves a blank frame.
  client.issue(RemoveSource{SourceSlot::Camera});
  rig.run(milliseconds(100));
  CHECK(is_color(pixel(*rig.preview.take(), 160, 90), 0x000000));
}

OBSUNIX_TEST(deepfilter_removes_mic_noise_before_the_shared_aac_mix) {
  if (!std::getenv("OBSUNIX_DEEPFILTER_DIR")) return;
  auto config = test_config();
  config.audio_max_buffer_ms = 1200;
  Rig rig(config);
  rig.mic_on = false;
  rig.engine->set_mic_settings({.noise_suppression = true});
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(320, 180, kRed));
  AudioBlock noise;
  noise.frame_count = 48000;
  noise.layout = ChannelLayout::Mono;
  auto samples = std::make_shared<std::vector<float>>(noise.frame_count);
  std::mt19937 random(42);
  for (auto& s : *samples) s = std::uniform_real_distribution<float>(-0.4f, 0.4f)(random);
  noise.samples = samples;
  rig.engine->on_audio_block(SourceSlot::Microphone, kMicSession, noise);
  const auto tone = obsunix::testing::make_sine_block(48000, ChannelLayout::Mono, 48000, 440, 0.2f, {});
  rig.engine->on_audio_block(SourceSlot::SystemAudio, SessionId{21}, tone);
  REQUIRE(wait_until([&] { return rig.engine->stats().audio.filter_ready_frames == noise.frame_count; }));

  CollectingSink sink;
  rig.engine->attach(OutputKind::Recording, sink);
  rig.run(milliseconds(950));
  rig.engine->stop();
  const auto stats = rig.engine->stats();
  CHECK(stats.audio.filtered_frames > 44000);
  CHECK_EQ(stats.system_audio.filtered_frames, 0u);
  const auto audio = decode_audio(sink.packets());
  const auto rms = audio.rms(0.4, 0.8);
  CHECK(rms > 0.12 && rms < 0.16);  // only the 0.2 peak system tone remains
}

OBSUNIX_TEST(system_audio_is_mixed_with_the_microphone_at_its_own_volume) {
  Rig rig;
  rig.mic_amplitude = 0.2f;
  CollectingSink sink;
  rig.engine->attach(OutputKind::Recording, sink);
  rig.engine->activate_source(SourceSlot::Screen, kScreenSession);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  rig.engine->activate_source(SourceSlot::Microphone, kMicSession);
  constexpr SessionId kSystem{21};
  rig.engine->activate_source(SourceSlot::SystemAudio, kSystem);

  // The system plays the microphone's tone in phase, so the two amplitudes add.
  std::uint64_t played = 0;
  const auto play = [&] {
    auto s = std::make_shared<std::vector<float>>();
    for (int i = 0; i < 480; ++i) {
      const float v = 0.4f * static_cast<float>(
          std::sin(2 * 3.14159265358979 * 440.0 * double(played++) / 48000.0));
      s->push_back(v);
      s->push_back(v);
    }
    AudioBlock b;
    b.frame_count = 480;
    b.samples = s;
    rig.engine->on_audio_block(SourceSlot::SystemAudio, kSystem, b);
  };
  rig.run(seconds(2), play);
  rig.engine->set_system_audio_settings({1.0f, true});
  rig.run(seconds(2), play);
  rig.engine->stop();

  const auto audio = decode_audio(sink.packets());
  CHECK(audio.rms(0.5, 1.5) > 0.39);  // 0.6 peak
  CHECK(audio.rms(0.5, 1.5) < 0.46);
  CHECK(audio.rms(2.7, 3.7) > 0.12);  // muted: only the 0.2 peak of the mic
  CHECK(audio.rms(2.7, 3.7) < 0.16);
  CHECK_EQ(rig.engine->stats().audio.underruns, 0u);
}

namespace {
// A solid opaque picture filling the box it is asked for, counting the calls.
class SolidRasterizer final : public OverlayRasterizer {
 public:
  std::optional<VideoFrame> render(const Overlay&, Size box) override {
    ++renders;
    return solid(box.width, box.height, kGreen);
  }
  int renders = 0;
};
}  // namespace

OBSUNIX_TEST(overlays_are_drawn_once_and_follow_their_scene) {
  Rig rig;
  const auto rasterizer = std::make_shared<SolidRasterizer>();
  rig.engine->set_overlay_rasterizer(rasterizer);
  Scene scene;
  apply_preset(scene, Layout::ScreenOnly);
  Overlay o;
  o.id = OverlayId{1};
  o.content = "hello";
  o.box(CanvasId::Horizontal) = {{0.0f, 0.0f, 0.5f, 0.5f}, true};
  o.box(CanvasId::Vertical) = {{0.0f, 0.0f, 0.5f, 0.5f}, false};
  scene.overlays.push_back(o);
  rig.engine->set_scene(scene);
  rig.engine->set_scene(scene);  // unchanged: nothing is drawn again
  CHECK_EQ(rasterizer->renders, 1);

  rig.run(milliseconds(100));
  auto frame = rig.preview.take();
  REQUIRE(frame.has_value());
  const auto at = [&](std::uint32_t x, std::uint32_t y) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(frame->plane_bytes(0).data()) +
                    std::size_t{y} * frame->planes[0].stride + std::size_t{x} * 4;
    return std::array<int, 3>{p[2], p[1], p[0]};
  };
  CHECK(at(40, 40) == (std::array<int, 3>{0, 255, 0}));
  CHECK(at(250, 150) == (std::array<int, 3>{0, 0, 0}));

  scene.overlays.clear();
  rig.engine->set_scene(scene);
  rig.run(milliseconds(100));
  frame = rig.preview.take();
  REQUIRE(frame.has_value());
  CHECK(at(40, 40) == (std::array<int, 3>{0, 0, 0}));
}
