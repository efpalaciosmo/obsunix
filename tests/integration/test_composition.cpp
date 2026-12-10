// The application assembled by Composition: screen capture (P1) feeding the
// media engine (P3) through the core's state, with the preview as the observable
// result that the studio (P6) displays.

#include <chrono>

#ifdef OBSUNIX_APP_HAVE_DEVICES
#include "fake_backend.hpp"
#include "obsunix/devices/device_adapter.hpp"
#endif
#include "obsunix/testing/mini_test.hpp"
#include "rig.hpp"
#include "unavailable.hpp"

using namespace obsunix;
using namespace obsunix::app;
using namespace obsunix::app::testing;
using std::chrono::milliseconds;

OBSUNIX_TEST(composition_without_desktop_backends_explains_every_failure) {
  CompositionOptions options;
  options.desktop_backends = false;
  auto app = Composition::create(std::move(options));
  obsunix::testing::HeadlessClient client(app->core());
  CHECK(app->engine() == nullptr);

  client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK_EQ(client.state().source(SourceSlot::Screen).status, SourceStatus::Failed);
  CHECK_EQ(client.state().source(SourceSlot::Screen).reason->kind, ErrorKind::Unavailable);
}

OBSUNIX_TEST(composition_names_the_missing_packet_for_each_unintegrated_part) {
  App app;
  app.client->issue(SelectSource{SourceSlot::Camera, std::string("cam0")});
  const auto camera = app.state().source(SourceSlot::Camera);
  CHECK_EQ(camera.status, SourceStatus::Failed);
  CHECK(camera.reason->message.find("Camera") != std::string::npos);

  app.open_screen();
  app.client->issue(SetRecordingLocation{"/tmp/obsunix-test"});
  app.client->issue(StartRecording{});
  CHECK_EQ(app.state().recording.phase, RecordingPhase::Failed);
  CHECK(app.state().recording.reason->message.find("P4") != std::string::npos);

  app.client->issue(AddDestination{"main", "rtmp://localhost/live", "key"});
  app.client->issue(StartBroadcast{});
  CHECK_EQ(app.state().destinations.at(0).phase, StreamPhase::Failed);
  CHECK(app.state().destinations.at(0).reason->message.find("P5") != std::string::npos);

  const auto lines = app.composition->describe();
  bool says_p4 = false, says_p5 = false, says_microphone = false;
  for (const auto& l : lines) {
    says_p4 = says_p4 || l.find("P4") != std::string::npos;
    says_p5 = says_p5 || l.find("P5") != std::string::npos;
    says_microphone = says_microphone || l.find("microphone: stand-in") != std::string::npos;
  }
  CHECK(says_p4);
  CHECK(says_p5);
  CHECK(says_microphone);  // the rig keeps the real devices closed
}

#ifdef OBSUNIX_APP_HAVE_DEVICES

OBSUNIX_TEST(an_injected_p2_microphone_reports_its_level_and_its_loss_through_the_composition) {
  auto backend = std::make_shared<obsunix::devices::testing::FakeBackend>();
  CompositionOptions options;
  options.make_microphone = [backend](VideoSink&, AudioSink& audio) {
    obsunix::devices::DeviceAdapterDeps deps;
    deps.slot = SourceSlot::Microphone;
    deps.backend = backend;
    deps.audio = &audio;
    return std::unique_ptr<CaptureAdapter>(obsunix::devices::make_device_adapter(std::move(deps)));
  };
  App app(std::move(options));
  CHECK(!app.composition->mic_level().has_value());  // nothing open yet

  app.client->issue(SelectSource{SourceSlot::Microphone, std::string("usb-mic")});
  app.client->pump();
  CHECK_EQ(app.state().source(SourceSlot::Microphone).status, SourceStatus::Active);
  REQUIRE(app.composition->mic_level().has_value());

  // A full-scale tone shows on the meter the studio draws.
  backend->listener(0)->audio(obsunix::devices::testing::sine_block(1024, 1.0f));
  CHECK(app.composition->mic_level().value_or(0.0f) > 0.95f);

  // Unplugging the microphone marks that source unavailable and clears the meter.
  backend->listener(0)->ended({ErrorKind::Unavailable, "The microphone was disconnected"});
  app.client->pump();
  CHECK_EQ(app.state().source(SourceSlot::Microphone).status, SourceStatus::Unavailable);
  CHECK_EQ(app.state().source(SourceSlot::Microphone).reason->kind, ErrorKind::InputLost);
}

#endif

#ifdef OBSUNIX_APP_HAVE_MEDIA

OBSUNIX_TEST(screen_capture_reaches_the_preview_through_core_and_media_engine) {
  App app;
  REQUIRE(app.composition->engine() != nullptr);
  app.composition->engine()->start();  // already started by create(); idempotent
  auto& receiver = app.open_screen();
  CHECK_EQ(app.state().source(SourceSlot::Screen).status, SourceStatus::Active);

  receiver.send_color(0x2060C0);
  app.tick(milliseconds(100));
  auto frame = app.composition->preview().take();
  REQUIRE(frame.has_value());
  CHECK_EQ(frame->width, 320u);
  CHECK_EQ(frame->height, 180u);
  CHECK(is_color(*frame, 160, 90, 0x2060C0));  // the screen fills the canvas center
}

OBSUNIX_TEST(replacement_first_frame_is_kept_when_it_arrives_before_the_core_pumps) {
  App app;
  auto& first = app.open_screen(7);
  first.send_color(0xC02020);  // red
  app.tick(milliseconds(100));
  REQUIRE(app.composition->preview().take().has_value());

  // Replace the source. The new stream opens and sends its only frame (a share
  // that never changes sends no more) before the core processes `opened`.
  app.client->issue(SelectSource{SourceSlot::Screen, std::nullopt});
  CHECK(app.state().source(SourceSlot::Screen).replacement_pending());
  int fd = -1;
  app.portal->grant(app.portal->last(), {display_stream(8)}, new_remote(&fd));
  auto& second = app.receivers->at(1);
  second.negotiated();
  second.send_color(0x2020C0);  // blue; the engine still has the old session as current
  app.tick(milliseconds(100));
  auto before = app.composition->preview().take();
  REQUIRE(before.has_value());
  CHECK(is_color(*before, 160, 90, 0xC02020));  // still the first source, as designed

  app.client->pump();  // the core makes the new session current
  app.tick(milliseconds(100));
  auto after = app.composition->preview().take();
  REQUIRE(after.has_value());
  CHECK(is_color(*after, 160, 90, 0x2020C0));  // replayed, not lost
}

OBSUNIX_TEST(cancelled_replacement_keeps_the_current_picture) {
  App app;
  auto& first = app.open_screen();
  first.send_color(0xC02020);
  app.tick(milliseconds(100));

  app.client->issue(SelectSource{SourceSlot::Screen, std::nullopt});
  app.portal->cancel(app.portal->last());  // the user dismisses the second picker
  app.client->pump();
  CHECK_EQ(app.state().source(SourceSlot::Screen).status, SourceStatus::Active);

  app.composition->preview().take();
  first.send_color(0xC02020);
  app.tick(milliseconds(100));
  auto frame = app.composition->preview().take();
  REQUIRE(frame.has_value());
  CHECK(is_color(*frame, 160, 90, 0xC02020));
}

OBSUNIX_TEST(losing_the_share_blanks_the_preview_and_reports_unavailable) {
  App app;
  auto& receiver = app.open_screen();
  receiver.send_color(0x2060C0);
  app.tick(milliseconds(100));
  REQUIRE(app.composition->preview().take().has_value());

  app.portal->end_share(app.portal->last());  // "stop sharing" in the desktop
  app.client->pump();
  CHECK_EQ(app.state().source(SourceSlot::Screen).status, SourceStatus::Unavailable);

  app.tick(milliseconds(100));
  auto frame = app.composition->preview().take();
  REQUIRE(frame.has_value());
  CHECK(is_color(*frame, 160, 90, 0x000000));  // no picture, not a frozen one
}

OBSUNIX_TEST(scene_commands_reach_the_media_engine) {
  App app;
  app.open_screen();
  app.client->issue(SetLayout{Layout::ScreenWithCameraOverlay});
  CHECK_EQ(app.composition->engine()->layout(), Layout::ScreenWithCameraOverlay);
  app.client->issue(SetMicGain{2.0f});
  app.client->issue(SetMicMuted{true});
  const auto mic = app.composition->engine()->stats().mic;
  CHECK_EQ(mic.gain, 2.0f);
  CHECK(mic.muted);
}

OBSUNIX_TEST(removing_the_source_releases_the_capture_session) {
  App app;
  app.open_screen();
  const auto handle = app.portal->last();
  app.client->issue(RemoveSource{SourceSlot::Screen});
  CHECK_EQ(app.state().source(SourceSlot::Screen).status, SourceStatus::Disabled);
  CHECK(app.portal->closed(handle));
}

OBSUNIX_TEST(destroying_the_application_with_a_live_share_closes_it) {
  std::shared_ptr<FakePortal> portal;
  {
    App app;
    app.open_screen();
    portal = app.portal;
    CHECK(!portal->closed(portal->last()));
  }
  CHECK(portal->closed(portal->last()));
}

namespace {

// What a real recording adapter (P4) does with the engine: subscribe on start.
class EngineBackedRecording final : public RecordingAdapter, public PacketSink {
 public:
  explicit EngineBackedRecording(PacketDistributor& distributor) : distributor_(distributor) {}
  void start(const RecordingRequest& request, RecordingEvents& events) override {
    started_ = true;
    distributor_.attach(OutputKind::Recording, *this);
    events.started(request.session);
  }
  void stop(SessionId) override { distributor_.detach(OutputKind::Recording); }
  void on_packet(const EncodedPacket& packet) override {
    std::lock_guard lock(mu_);
    packets_.push_back(packet);
  }
  std::vector<EncodedPacket> packets() const { std::lock_guard l(mu_); return packets_; }
  bool started_ = false;

 private:
  PacketDistributor& distributor_;
  mutable std::mutex mu_;
  std::vector<EncodedPacket> packets_;
};

}  // namespace

OBSUNIX_TEST(recording_start_follows_what_the_encoder_can_do) {
  EngineBackedRecording* recording = nullptr;
  CompositionOptions options;
  options.make_recording = [&](PacketDistributor& d) {
    auto r = std::make_unique<EngineBackedRecording>(d);
    recording = r.get();
    return r;
  };
  App app(std::move(options));
  REQUIRE(recording != nullptr);
  auto& receiver = app.open_screen();
  receiver.send_color(0x2060C0);
  app.client->issue(SetRecordingLocation{"/tmp/obsunix-test"});

  const auto encoder = app.composition->engine()->encoder_summary();
  app.client->issue(StartRecording{});

  if (!encoder) {
    // No usable encoder on this machine: the start fails at once, with the
    // engine's own reason, and the output never subscribed to packets.
    CHECK_EQ(app.state().recording.phase, RecordingPhase::Failed);
    CHECK_EQ(app.state().recording.reason->message, encoder.error().message);
    CHECK(!recording->started_);
    std::fprintf(stderr, "  note: no encoder here (%s); encoded-output half not exercised\n",
                 encoder.error().message.c_str());
    return;
  }

  CHECK_EQ(app.state().recording.phase, RecordingPhase::Recording);
  // Drive two seconds of media time; the encoder works on its own threads.
  for (int i = 0; i < 70; ++i) app.tick(milliseconds(33));
  const bool got_packets = obsunix::screencast::testing::wait_until(
      [&] { return recording->packets().size() > 10; }, 5000);
  CHECK(got_packets);
  const auto packets = recording->packets();
  REQUIRE(!packets.empty());
  // Headers first, then media beginning at a video keyframe (P3's attach rule).
  CHECK(packets.front().codec_config);
  bool saw_keyframe = false, saw_audio = false;
  for (const auto& p : packets) {
    saw_keyframe = saw_keyframe || (p.track == TrackKind::Video && p.keyframe && !p.codec_config);
    saw_audio = saw_audio || (p.track == TrackKind::Audio && !p.codec_config);
  }
  CHECK(saw_keyframe);
  CHECK(saw_audio);

  app.client->issue(StopRecording{});
}

#ifdef OBSUNIX_APP_HAVE_DEVICES

// A camera frame that is red on its left half and blue on its right half must
// reach the preview the same way round: nothing between the device and the
// studio mirrors the picture.
OBSUNIX_TEST(a_camera_picture_keeps_its_left_and_right_all_the_way_to_the_preview) {
  auto backend = std::make_shared<obsunix::devices::testing::FakeBackend>();
  CompositionOptions options;
  options.make_camera = [backend](VideoSink& video, AudioSink&) {
    obsunix::devices::DeviceAdapterDeps deps;
    deps.slot = SourceSlot::Camera;
    deps.backend = backend;
    deps.video = &video;
    return std::unique_ptr<CaptureAdapter>(obsunix::devices::make_device_adapter(std::move(deps)));
  };
  App app(std::move(options));
  app.client->issue(SetLayout{Layout::CameraOnly});
  app.client->issue(SelectSource{SourceSlot::Camera, std::string("cam")});
  app.client->pump();
  REQUIRE_EQ(app.state().source(SourceSlot::Camera).status, SourceStatus::Active);

  constexpr std::uint32_t W = 64, H = 36;  // 16:9, the canvas aspect
  std::vector<std::byte> px(std::size_t{W} * H * 4);
  for (std::uint32_t y = 0; y < H; ++y) {
    for (std::uint32_t x = 0; x < W; ++x) {
      auto* p = px.data() + (std::size_t{y} * W + x) * 4;
      const bool left = x < W / 2;
      p[0] = std::byte{left ? std::uint8_t{0} : std::uint8_t{255}};  // B
      p[1] = std::byte{0};                                           // G
      p[2] = std::byte{left ? std::uint8_t{255} : std::uint8_t{0}};  // R
      p[3] = std::byte{255};
    }
  }
  VideoFrame frame;
  frame.width = W;
  frame.height = H;
  frame.format = PixelFormat::Bgra8;
  frame.planes[0] = {0, W * 4};
  frame.storage = std::make_shared<MemoryFrameStorage>(std::move(px));
  backend->listener(0)->video(frame);

  app.tick(milliseconds(100));
  auto preview = app.composition->preview().take();
  REQUIRE(preview.has_value());
  CHECK(is_color(*preview, 40, 90, 0xFF0000));   // left is red
  CHECK(is_color(*preview, 280, 90, 0x0000FF));  // right is blue
}

#endif  // OBSUNIX_APP_HAVE_DEVICES

#endif  // OBSUNIX_APP_HAVE_MEDIA
