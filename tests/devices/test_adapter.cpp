#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include "fake_backend.hpp"
#include "obsunix/devices/device_adapter.hpp"
#include "obsunix/obsunix.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::devices;
using namespace obsunix::devices::testing;

namespace {

class CaptureLog final : public CaptureEvents {
 public:
  struct Event {
    enum Kind { Opened, Cancelled, Failed, Lost } kind;
    SessionId session;
    SourceDescriptor descriptor;
    Reason reason;
  };
  void opened(SessionId s, SourceDescriptor d) override { push({Event::Opened, s, std::move(d), {}}); }
  void cancelled(SessionId s) override { push({Event::Cancelled, s, {}, {}}); }
  void failed(SessionId s, Reason r) override { push({Event::Failed, s, {}, std::move(r)}); }
  void lost(SessionId s, Reason r) override { push({Event::Lost, s, {}, std::move(r)}); }

  std::vector<Event> events() const { std::lock_guard l(mu_); return events_; }
  std::size_t count() const { std::lock_guard l(mu_); return events_.size(); }
  Event last() const { std::lock_guard l(mu_); return events_.back(); }

 private:
  void push(Event e) { std::lock_guard l(mu_); events_.push_back(std::move(e)); }
  mutable std::mutex mu_;
  std::vector<Event> events_;
};

class RecordingSink final : public VideoSink, public AudioSink {
 public:
  struct Audio { SessionId session; AudioBlock block; };
  struct Video { SourceSlot slot; SessionId session; MediaTime pts; };
  void on_video_frame(SourceSlot slot, SessionId s, const VideoFrame& f) override {
    std::lock_guard l(mu_);
    video_.push_back({slot, s, f.pts});
  }
  void on_audio_block(SourceSlot, SessionId s, const AudioBlock& b) override {
    std::lock_guard l(mu_);
    audio_.push_back({s, b});
  }
  std::vector<Audio> audio() const { std::lock_guard l(mu_); return audio_; }
  std::vector<Video> video() const { std::lock_guard l(mu_); return video_; }

 private:
  mutable std::mutex mu_;
  std::vector<Audio> audio_;
  std::vector<Video> video_;
};

struct Rig {
  std::shared_ptr<FakeBackend> backend = std::make_shared<FakeBackend>();
  RecordingSink sink;
  CaptureLog events;
  std::unique_ptr<DeviceAdapter> adapter;

  explicit Rig(SourceSlot slot) {
    backend->devices = {{kDefaultDevice, "Default"}, {"usb-mic", "USB microphone"}};
    DeviceAdapterDeps deps;
    deps.slot = slot;
    deps.backend = backend;
    deps.video = &sink;
    deps.audio = &sink;
    adapter = make_device_adapter(std::move(deps));
  }
  void open(SessionId s, SourceSlot slot, std::optional<std::string> device = "usb-mic") {
    adapter->open(OpenRequest{slot, s, std::move(device)}, events);
  }
};

constexpr SessionId kS1{1};
constexpr SessionId kS2{2};

float peak_of(const AudioBlock& b) {
  float p = 0;
  for (const float s : b.interleaved()) p = std::max(p, std::fabs(s));
  return p;
}

}  // namespace

OBSUNIX_TEST(microphone_lists_its_devices_with_the_right_slot) {
  Rig rig(SourceSlot::Microphone);
  const auto mics = rig.adapter->list_sources(SourceSlot::Microphone);
  REQUIRE_EQ(mics.size(), 2u);
  CHECK_EQ(mics[0].device_id, std::string(kDefaultDevice));
  CHECK_EQ(mics[1].device_id, std::string("usb-mic"));
  CHECK_EQ(mics[1].label, std::string("USB microphone"));
  CHECK_EQ(mics[1].slot, SourceSlot::Microphone);
  // Only its own slot: the screen and camera lists are not this adapter's.
  CHECK(rig.adapter->list_sources(SourceSlot::Camera).empty());
  CHECK(rig.adapter->list_sources(SourceSlot::Screen).empty());
}

OBSUNIX_TEST(microphone_open_reports_the_device_and_blocks_reach_the_sink) {
  Rig rig(SourceSlot::Microphone);
  rig.open(kS1, SourceSlot::Microphone);
  REQUIRE_EQ(rig.events.count(), 1u);
  const auto opened = rig.events.last();
  CHECK(opened.kind == CaptureLog::Event::Opened);
  CHECK_EQ(opened.session, kS1);
  CHECK_EQ(opened.descriptor.slot, SourceSlot::Microphone);
  CHECK_EQ(opened.descriptor.device_id, std::string("usb-mic"));
  CHECK_EQ(opened.descriptor.label, std::string("Fake usb-mic"));

  auto listener = rig.backend->listener(0);
  REQUIRE(listener != nullptr);
  listener->audio(sine_block(480, 0.5f));
  listener->audio(sine_block(480, 0.5f, 440.0f, 480));
  const auto blocks = rig.sink.audio();
  REQUIRE_EQ(blocks.size(), 2u);
  CHECK_EQ(blocks[0].session, kS1);
  CHECK_EQ(blocks[0].block.frame_count, 480u);
}

// The known sample the packet hands to the media engine's gain and mute checks:
// a 440 Hz tone, peak 0.5, delivered raw. The adapter must not alter it, so the
// engine's apply_mic_settings is the only place gain and mute act.
OBSUNIX_TEST(microphone_delivers_the_known_sample_untouched_for_gain_and_mute) {
  Rig rig(SourceSlot::Microphone);
  rig.open(kS1, SourceSlot::Microphone);
  const AudioBlock tone = sine_block(1024, 0.5f);
  rig.backend->listener(0)->audio(tone);
  const auto got = rig.sink.audio().at(0).block;
  REQUIRE(got.samples != nullptr);
  CHECK(*got.samples == *tone.samples);  // bit-exact

  MicSettings mic;
  mic.gain = 1.0f;
  CHECK(std::fabs(peak_of(apply_mic_settings(got, mic)) - 0.5f) < 1e-4f);
  mic.gain = 1.5f;
  CHECK(std::fabs(peak_of(apply_mic_settings(got, mic)) - 0.75f) < 1e-3f);
  mic.gain = MicSettings::kMaxGain;  // 2.0 would exceed full scale: clamped
  CHECK(peak_of(apply_mic_settings(got, mic)) <= 1.0f);
  mic.gain = 1.0f;
  mic.muted = true;
  CHECK_EQ(peak_of(apply_mic_settings(got, mic)), 0.0f);
  CHECK_EQ(apply_mic_settings(got, mic).frame_count, got.frame_count);  // timing kept
}

OBSUNIX_TEST(microphone_level_follows_the_input_before_gain) {
  Rig rig(SourceSlot::Microphone);
  CHECK(!rig.adapter->level().has_value());  // nothing open

  rig.open(kS1, SourceSlot::Microphone);
  const auto silent = rig.adapter->level();
  REQUIRE(silent.has_value());
  CHECK_EQ(*silent, 0.0f);

  auto listener = rig.backend->listener(0);
  listener->audio(sine_block(1024, 1.0f));  // full scale: 0 dBFS
  const float loud = rig.adapter->level().value_or(-1.0f);
  CHECK(loud > 0.99f && loud <= 1.0f);

  // Let the loud reading fall away; the meter decays over polls on purpose.
  for (int i = 0; i < 80; ++i) rig.adapter->level();
  CHECK_EQ(*rig.adapter->level(), 0.0f);

  listener->audio(sine_block(1024, 0.001f));  // -60 dBFS: the floor
  CHECK(*rig.adapter->level() < 0.1f);

  // After a loud sound the reading falls over several polls rather than
  // snapping to zero, and returns to zero when the sound stops.
  listener->audio(sine_block(1024, 0.5f));
  const float a = *rig.adapter->level();
  const float b = *rig.adapter->level();
  const float c = *rig.adapter->level();
  CHECK(a > b && b > c);
  CHECK(a > 0.85f && a < 0.95f);  // 0.5 is about -6 dBFS
  for (int i = 0; i < 80; ++i) rig.adapter->level();
  CHECK_EQ(*rig.adapter->level(), 0.0f);

  rig.adapter->close(kS1);
  CHECK(!rig.adapter->level().has_value());  // closed again
}

OBSUNIX_TEST(camera_frames_reach_the_sink_for_the_camera_slot) {
  Rig rig(SourceSlot::Camera);
  rig.open(kS1, SourceSlot::Camera, std::string("usb-cam"));
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK_EQ(rig.events.last().descriptor.slot, SourceSlot::Camera);
  auto listener = rig.backend->listener(0);
  listener->video(solid_frame(64, 32, std::chrono::milliseconds(5)));
  listener->video(solid_frame(64, 32, std::chrono::milliseconds(38)));
  const auto frames = rig.sink.video();
  REQUIRE_EQ(frames.size(), 2u);
  CHECK_EQ(frames[0].slot, SourceSlot::Camera);
  CHECK_EQ(frames[0].session, kS1);
  CHECK_EQ(frames[1].pts, MediaTime(std::chrono::milliseconds(38)));
  CHECK(!rig.adapter->level().has_value());  // a camera has no level
}

OBSUNIX_TEST(an_open_that_fails_reports_the_reason_and_releases_the_stream) {
  Rig rig(SourceSlot::Camera);
  rig.backend->auto_open = false;
  rig.open(kS1, SourceSlot::Camera, std::string("usb-cam"));
  CHECK_EQ(rig.events.count(), 0u);  // opening: the camera prompt may be showing
  CHECK_EQ(rig.backend->alive->load(), 1);

  rig.backend->listener(0)->ended({ErrorKind::PermissionDenied, "Camera access was denied"});
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Failed);  // not "lost": it never opened
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::PermissionDenied);
  CHECK(wait_until([&] { return rig.backend->alive->load() == 0; }));
}

OBSUNIX_TEST(a_device_that_goes_away_is_lost_and_released) {
  Rig rig(SourceSlot::Microphone);
  rig.open(kS1, SourceSlot::Microphone);
  rig.backend->listener(0)->ended({ErrorKind::Unavailable, "The microphone was disconnected"});
  REQUIRE_EQ(rig.events.count(), 2u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Lost);
  CHECK_EQ(rig.events.last().session, kS1);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::InputLost);  // normalized
  CHECK(wait_until([&] { return rig.backend->alive->load() == 0; }));
  // The core need not call close() for a lost device; the meter must still stop.
  CHECK(!rig.adapter->level().has_value());

  // Nothing more from a session that ended.
  rig.backend->listener(0)->audio(sine_block(480, 0.5f));
  CHECK_EQ(rig.sink.audio().size(), 0u);
}

OBSUNIX_TEST(close_stops_delivery_releases_the_device_and_is_idempotent) {
  Rig rig(SourceSlot::Microphone);
  rig.open(kS1, SourceSlot::Microphone);
  auto listener = rig.backend->listener(0);
  REQUIRE(listener != nullptr);
  CHECK_EQ(rig.backend->alive->load(), 1);

  rig.adapter->close(kS1);
  CHECK_EQ(rig.backend->alive->load(), 0);  // synchronous: released on return
  listener->audio(sine_block(480, 0.5f));    // a straggler from the media thread
  listener->ended({ErrorKind::Unavailable, "late"});
  CHECK_EQ(rig.sink.audio().size(), 0u);
  CHECK_EQ(rig.events.count(), 1u);  // only the original opened

  rig.adapter->close(kS1);           // again
  rig.adapter->close(SessionId{99});  // unknown
  CHECK_EQ(rig.events.count(), 1u);
}

OBSUNIX_TEST(replacing_a_device_runs_two_sessions_and_loss_names_the_right_one) {
  Rig rig(SourceSlot::Microphone);
  rig.open(kS1, SourceSlot::Microphone, std::string("usb-mic"));
  rig.open(kS2, SourceSlot::Microphone, std::string(kDefaultDevice));
  REQUIRE_EQ(rig.events.count(), 2u);
  CHECK_EQ(rig.backend->alive->load(), 2);

  rig.backend->listener(1)->audio(sine_block(480, 0.5f));
  rig.adapter->close(kS1);  // the core releases the replaced device
  CHECK_EQ(rig.backend->alive->load(), 1);

  rig.backend->listener(1)->ended({ErrorKind::InputLost, "gone"});
  REQUIRE_EQ(rig.events.count(), 3u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Lost);
  CHECK_EQ(rig.events.last().session, kS2);
  CHECK_EQ(rig.sink.audio().at(0).session, kS2);
}

OBSUNIX_TEST(requests_for_another_slot_or_without_a_backend_fail_cleanly) {
  Rig rig(SourceSlot::Microphone);
  rig.adapter->open(OpenRequest{SourceSlot::Camera, kS1, std::string("cam")}, rig.events);
  REQUIRE_EQ(rig.events.count(), 1u);
  CHECK(rig.events.last().kind == CaptureLog::Event::Failed);
  CHECK_EQ(rig.events.last().reason.kind, ErrorKind::Rejected);
  CHECK_EQ(rig.backend->opens(), 0u);

  DeviceAdapterDeps none;
  none.slot = SourceSlot::Camera;
  auto bare = make_device_adapter(std::move(none));
  CaptureLog log;
  bare->open(OpenRequest{SourceSlot::Camera, kS1, std::string("cam")}, log);
  REQUIRE_EQ(log.count(), 1u);
  CHECK_EQ(log.last().reason.kind, ErrorKind::Unavailable);
  CHECK(bare->list_sources(SourceSlot::Camera).empty());
}

OBSUNIX_TEST(destroying_the_adapter_releases_every_open_device) {
  auto backend = std::make_shared<FakeBackend>();
  {
    RecordingSink sink;
    CaptureLog events;
    DeviceAdapterDeps deps;
    deps.slot = SourceSlot::Microphone;
    deps.backend = backend;
    deps.audio = &sink;
    auto adapter = make_device_adapter(std::move(deps));
    adapter->open(OpenRequest{SourceSlot::Microphone, kS1, std::string("a")}, events);
    adapter->open(OpenRequest{SourceSlot::Microphone, kS2, std::string("b")}, events);
    CHECK_EQ(backend->alive->load(), 2);
  }
  CHECK_EQ(backend->alive->load(), 0);
}

OBSUNIX_TEST(microphone_adapter_drives_the_core_through_select_loss_and_replacement) {
  obsunix::testing::FakeBackends fakes;
  Rig rig(SourceSlot::Microphone);
  CoreAdapters adapters{fakes.screen, fakes.camera, *rig.adapter, fakes.recording, fakes.streaming};
  Core core(adapters, fakes.clock);
  obsunix::testing::HeadlessClient client(core);

  client.issue(ListSources{SourceSlot::Microphone});
  core.pump();

  client.issue(SelectSource{SourceSlot::Microphone, std::string("usb-mic")});
  core.pump();
  const auto first = client.state().source(SourceSlot::Microphone);
  CHECK_EQ(first.status, SourceStatus::Active);
  CHECK_EQ(first.descriptor->device_id, std::string("usb-mic"));

  // Replacing it: the old one keeps running until the new one is open.
  client.issue(SelectSource{SourceSlot::Microphone, std::string(kDefaultDevice)});
  core.pump();
  CHECK_EQ(client.state().source(SourceSlot::Microphone).descriptor->device_id,
           std::string(kDefaultDevice));
  CHECK(wait_until([&] { return rig.backend->alive->load() == 1; }));  // the old one released

  // Unplugging the device that is current marks the microphone unavailable.
  rig.backend->listener(1)->ended({ErrorKind::Unavailable, "unplugged"});
  core.pump();
  const auto lost = client.state().source(SourceSlot::Microphone);
  CHECK_EQ(lost.status, SourceStatus::Unavailable);
  CHECK_EQ(lost.reason->kind, ErrorKind::InputLost);
  CHECK(client.mirrors_core());
}
