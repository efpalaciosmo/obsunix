// P4 tests: the recording adapter against the media engine's real packets, with
// the written file demuxed and decoded to verify it.

#include <spawn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "media_probe.hpp"
#include "obsunix/core.hpp"
#include "obsunix/media/engine.hpp"
#include "obsunix/recording/recording.hpp"
#include "obsunix/testing/fakes.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"

using namespace obsunix;
using namespace obsunix::recording;
using namespace obsunix::recording::testing;
using obsunix::testing::ManualClock;
using obsunix::testing::make_test_video_frame;
namespace fs = std::filesystem;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {

constexpr std::uint32_t kRed = 0xFF0000, kGreen = 0x00FF00;
constexpr SessionId kScreen{11}, kMic{13};

// ------------------------------------------------------------------ helpers ----

struct TempDir {
  fs::path path;
  TempDir() {
    char templ[] = "/tmp/obsunix-recording-XXXXXX";
    path = ::mkdtemp(templ);
  }
  ~TempDir() {
    if (std::getenv("OBSUNIX_KEEP_TMP")) {  // inspect the files a failing run left
      std::printf("    kept %s\n", path.c_str());
      return;
    }
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(path, ec);
  }
  std::vector<fs::path> files() const {
    std::vector<fs::path> out;
    for (const auto& e : fs::directory_iterator(path)) out.push_back(e.path());
    return out;
  }
};

bool wait_until(const std::function<bool()>& pred, milliseconds timeout = seconds(20)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!pred()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return true;
}

// Records what the adapter reports.
class Events final : public RecordingEvents {
 public:
  void started(SessionId s) override { push("started", s, {}, {}, {}); }
  void saved(SessionId s, fs::path p) override { push("saved", s, std::move(p), {}, {}); }
  void failed(SessionId s, Reason r, std::optional<fs::path> partial) override {
    push("failed", s, {}, std::move(r), std::move(partial));
  }

  struct Entry {
    std::string what;
    SessionId session;
    fs::path path;
    Reason reason;
    std::optional<fs::path> partial;
  };

  std::vector<Entry> entries() const {
    std::lock_guard l(mu_);
    return entries_;
  }
  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto& e : entries()) out.push_back(e.what);
    return out;
  }
  // Waits for the saved/failed that ends a session.
  bool wait_final(SessionId s, milliseconds timeout = seconds(30)) const {
    return wait_until(
        [&] {
          for (const auto& e : entries())
            if (e.session == s && (e.what == "saved" || e.what == "failed")) return true;
          return false;
        },
        timeout);
  }
  Entry final_of(SessionId s) const {
    for (const auto& e : entries())
      if (e.session == s && (e.what == "saved" || e.what == "failed")) return e;
    return {};
  }

 private:
  void push(const char* what, SessionId s, fs::path p, Reason r, std::optional<fs::path> partial) {
    std::lock_guard l(mu_);
    entries_.push_back({what, s, std::move(p), std::move(r), std::move(partial)});
  }
  mutable std::mutex mu_;
  std::vector<Entry> entries_;
};

// A distributor the test drives by hand: it keeps the attached sink and counts.
class FakeDistributor final : public PacketDistributor {
 public:
  void attach(OutputKind kind, PacketSink& sink) override {
    std::lock_guard l(mu_);
    if (kind == OutputKind::Recording) {
      sink_ = &sink;
      ++attaches_;
    }
  }
  void detach(OutputKind kind) override {
    std::lock_guard l(mu_);
    if (kind == OutputKind::Recording && sink_) {
      sink_ = nullptr;
      ++detaches_;
    }
  }
  void subscribe(CanvasId, PacketSink&) override {}  // recording uses attach()
  void unsubscribe(PacketSink&) override {}
  bool attached() const { std::lock_guard l(mu_); return sink_ != nullptr; }
  int attaches() const { std::lock_guard l(mu_); return attaches_; }
  int detaches() const { std::lock_guard l(mu_); return detaches_; }

  // Delivers `packets` the way the engine's delivery thread would.
  void feed(const std::vector<EncodedPacket>& packets) {
    PacketSink* sink;
    {
      std::lock_guard l(mu_);
      sink = sink_;
    }
    if (!sink) return;
    for (const auto& p : packets) sink->on_packet(p);
  }

 private:
  mutable std::mutex mu_;
  PacketSink* sink_ = nullptr;
  int attaches_ = 0, detaches_ = 0;
};

class CollectingSink final : public PacketSink {
 public:
  void on_packet(const EncodedPacket& p) override {
    std::lock_guard l(mu_);
    packets_.push_back(p);
  }
  std::vector<EncodedPacket> packets() const { std::lock_guard l(mu_); return packets_; }
  std::size_t size() const { std::lock_guard l(mu_); return packets_.size(); }

 private:
  mutable std::mutex mu_;
  std::vector<EncodedPacket> packets_;
};

media::MediaConfig test_config() {
  media::MediaConfig c;
  c.width = 320;
  c.height = 180;
  c.video_bitrate_kbps = 1500;
  c.run_thread = false;
  return c;
}

// The engine, driven by a manual clock, with a red screen that turns green at
// the half-way point and a 440 Hz microphone.
struct Rig {
  ManualClock clock;
  PreviewMailbox preview;
  std::unique_ptr<media::MediaEngine> engine;
  std::uint64_t mic_frames = 0;

  Rig() {
    clock.set(seconds(100));
    auto made = media::MediaEngine::create(test_config(), clock, preview);
    REQUIRE(made.has_value());
    engine = std::move(*made);
    engine->start();
    engine->on_video_frame(SourceSlot::Screen, kScreen,
                           make_test_video_frame(640, 360, PixelFormat::Bgra8, 0xFF000000u | kRed, MediaTime{}));
  }
  ~Rig() { engine->stop(); }

  void run(milliseconds duration) {
    for (milliseconds t{0}; t < duration; t += milliseconds(10)) {
      auto s = std::make_shared<std::vector<float>>();
      for (int i = 0; i < 480; ++i) {
        const float v = 0.5f * static_cast<float>(std::sin(2 * 3.14159265358979 * 440.0 * double(mic_frames++) / 48000.0));
        s->push_back(v);
        s->push_back(v);
      }
      AudioBlock b;
      b.frame_count = 480;
      b.samples = s;
      engine->on_audio_block(SourceSlot::Microphone, kMic, b);
      clock.advance(milliseconds(10));
      engine->advance_to(clock.now());
    }
  }
  void make_screen_green() {
    engine->on_video_frame(SourceSlot::Screen, kScreen,
                           make_test_video_frame(640, 360, PixelFormat::Bgra8, 0xFF000000u | kGreen, MediaTime{}));
  }
};

bool have_encoders() {
  ManualClock clock;
  PreviewMailbox preview;
  auto made = media::MediaEngine::create(test_config(), clock, preview);
  if (!made) return false;
  const auto summary = (*made)->encoder_summary();
  if (!summary) std::printf("    no H.264/AAC encoder: %s\n", summary.error().message.c_str());
  return summary.has_value();
}

// `seconds_of_media` of encoded packets exactly as an output receives them:
// both configuration packets, then media from a keyframe.
const std::vector<EncodedPacket>& fixture_packets() {
  static const std::vector<EncodedPacket> packets = [] {
    std::vector<EncodedPacket> out;
    if (!have_encoders()) return out;
    Rig rig;
    CollectingSink sink;
    rig.engine->attach(OutputKind::Recording, sink);
    rig.run(milliseconds(1500));
    rig.make_screen_green();
    rig.run(milliseconds(1500));
    rig.engine->stop();
    return sink.packets();
  }();
  return packets;
}

#define NEED_ENCODERS()                                                    \
  if (fixture_packets().empty()) {                                         \
    std::printf("    skipped: no encoders in this environment\n");         \
    return;                                                                \
  }

RecordingRequest request(std::uint64_t session, const fs::path& dir) {
  return RecordingRequest{SessionId{session}, dir};
}

std::chrono::system_clock::time_point fixed_time() {
  return std::chrono::system_clock::from_time_t(1'800'000'000);
}

bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

}  // namespace

// ------------------------------------------------------------------- tests ----

OBSUNIX_TEST(recording_the_fixture_has_headers_then_a_keyframe) {
  NEED_ENCODERS();
  const auto& p = fixture_packets();
  REQUIRE(p.size() > 100);
  CHECK(p[0].codec_config && p[0].track == TrackKind::Video);
  CHECK(p[1].codec_config && p[1].track == TrackKind::Audio);
  CHECK(p[2].track == TrackKind::Video && p[2].keyframe);
}

OBSUNIX_TEST(recording_writes_a_matroska_file_that_decodes_with_the_right_tracks_and_times) {
  NEED_ENCODERS();
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  RecordingOptions options;
  options.clock = fixed_time;
  auto adapter = make_recording(distributor, options);
  REQUIRE(adapter != nullptr);

  adapter->start(request(1, dir.path), events);
  CHECK(distributor.attached());  // attaches in start()
  distributor.feed(fixture_packets());
  adapter->stop(SessionId{1});
  REQUIRE(events.wait_final(SessionId{1}));
  CHECK(!distributor.attached());  // detached before the file was finalized

  // started, then exactly one saved, no failure.
  const auto names = events.names();
  REQUIRE_EQ(names.size(), std::size_t{2});
  CHECK_EQ(names[0], std::string("started"));
  CHECK_EQ(names[1], std::string("saved"));
  const auto saved = events.final_of(SessionId{1});

  CHECK_EQ(saved.path.parent_path(), dir.path);
  CHECK_EQ(saved.path.extension().string(), std::string(".mkv"));
  CHECK(fs::file_size(saved.path) > 10'000);
  CHECK_EQ(dir.files().size(), std::size_t{1});

  const Probe probe = probe_file(saved.path);
  CHECK(probe.opened);
  if (!probe.opened) std::printf("    probe error: %s\n", probe.error.c_str());
  CHECK_EQ(probe.container, std::string("video/x-matroska"));
  CHECK_EQ(probe.video_codec, std::string("video/x-h264"));
  CHECK_EQ(probe.width, 320);
  CHECK_EQ(probe.height, 180);
  CHECK_EQ(probe.audio_codec, std::string("audio/mpeg"));
  CHECK_EQ(probe.audio_rate, 48000);
  CHECK_EQ(probe.audio_channels, 2);
  std::printf("    file: %ju bytes, duration %.3f s, %zu frames, audio %.3f s (rms %.3f)\n",
              static_cast<std::uintmax_t>(fs::file_size(saved.path)), probe.duration_s,
              probe.frames.size(), probe.audio_seconds, probe.audio_rms);

  // Three seconds of media: about 90 frames, timestamps rebased to start at zero and
  // increasing.
  CHECK(near(probe.duration_s, 3.0, 0.2));
  CHECK(probe.frames.size() >= 85 && probe.frames.size() <= 91);
  REQUIRE(!probe.frames.empty());
  CHECK(probe.frames.front().pts_s < 0.1);
  for (std::size_t i = 1; i < probe.frames.size(); ++i) {
    CHECK(probe.frames[i].pts_s > probe.frames[i - 1].pts_s);
  }
  CHECK(near(probe.frames.back().pts_s, 2.9, 0.15));

  // Picture: red first, green at the end (centre pixel is BGRA).
  CHECK(probe.frames.front().r > 200 && probe.frames.front().g < 60);
  CHECK(probe.frames.back().g > 200 && probe.frames.back().r < 60);

  // Audio: the 440 Hz tone at amplitude 0.5 (rms 0.35), aligned with the video start.
  CHECK(near(probe.audio_seconds, 3.0, 0.15));
  CHECK(probe.audio_rms > 0.25 && probe.audio_rms < 0.45);
  CHECK(probe.first_audio_pts_s >= 0 && probe.first_audio_pts_s < 0.1);
}

OBSUNIX_TEST(recording_repeated_recordings_get_distinct_files_even_in_the_same_second) {
  NEED_ENCODERS();
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  RecordingOptions options;
  options.clock = fixed_time;  // every recording gets the same timestamp
  auto adapter = make_recording(distributor, options);
  REQUIRE(adapter != nullptr);

  std::set<fs::path> paths;
  fs::path first;
  for (std::uint64_t n = 1; n <= 3; ++n) {
    adapter->start(request(n, dir.path), events);
    distributor.feed(fixture_packets());
    adapter->stop(SessionId{n});
    REQUIRE(events.wait_final(SessionId{n}));
    const auto last = events.final_of(SessionId{n});
    CHECK_EQ(last.what, std::string("saved"));
    if (n == 1) {
      first = last.path;
    } else {
      CHECK_EQ(last.path.stem().string(), first.stem().string() + "-" + std::to_string(n));
    }
    paths.insert(last.path);
  }
  CHECK_EQ(paths.size(), std::size_t{3});
  CHECK_EQ(dir.files().size(), std::size_t{3});
  CHECK_EQ(distributor.attaches(), 3);
  CHECK_EQ(distributor.detaches(), 3);
  for (const auto& p : paths) {
    const Probe probe = probe_file(p);
    CHECK(probe.opened);
    CHECK(probe.frames.size() >= 85);
  }
}

OBSUNIX_TEST(recording_a_save_folder_that_cannot_be_written_fails_without_leaving_files) {
  NEED_ENCODERS();
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  auto adapter = make_recording(distributor);
  REQUIRE(adapter != nullptr);

  struct Case { std::uint64_t id; fs::path location; const char* what; };
  std::vector<Case> cases;
  cases.push_back({1, dir.path / "missing", "missing folder"});
  {
    std::ofstream(dir.path / "a-file") << "x";
    cases.push_back({2, dir.path / "a-file", "a file instead of a folder"});
  }
  cases.push_back({3, "", "no location"});
  const bool can_test_permissions = ::geteuid() != 0;
  if (can_test_permissions) {
    fs::create_directory(dir.path / "locked");
    fs::permissions(dir.path / "locked", fs::perms::owner_read | fs::perms::owner_exec);
    cases.push_back({4, dir.path / "locked", "read-only folder"});
  }

  for (const auto& c : cases) {
    adapter->start(request(c.id, c.location), events);
    REQUIRE(events.wait_final(SessionId{c.id}));
    const auto last = events.final_of(SessionId{c.id});
    std::printf("    %-28s -> %s\n", c.what, last.reason.message.c_str());
    CHECK_EQ(last.what, std::string("failed"));
    CHECK(!last.partial.has_value());
    CHECK(!last.reason.message.empty());
    CHECK(last.reason.kind == ErrorKind::OutputFailed || last.reason.kind == ErrorKind::PermissionDenied);
    CHECK(!distributor.attached());
  }
  if (can_test_permissions) {
    CHECK(events.final_of(SessionId{4}).reason.kind == ErrorKind::PermissionDenied);
  }
  CHECK(!events.final_of(SessionId{1}).reason.message.empty());
  // Only the files the test made itself.
  CHECK_EQ(dir.files().size(), can_test_permissions ? std::size_t{2} : std::size_t{1} + 0);

  // The adapter is still usable afterwards.
  adapter->start(request(10, dir.path), events);
  distributor.feed(fixture_packets());
  adapter->stop(SessionId{10});
  REQUIRE(events.wait_final(SessionId{10}));
  CHECK_EQ(events.final_of(SessionId{10}).what, std::string("saved"));
}

OBSUNIX_TEST(recording_stopping_before_any_media_reports_failure_and_removes_the_empty_file) {
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  auto adapter = make_recording(distributor);
  REQUIRE(adapter != nullptr);
  adapter->start(request(1, dir.path), events);
  adapter->stop(SessionId{1});
  REQUIRE(events.wait_final(SessionId{1}));
  const auto last = events.final_of(SessionId{1});
  CHECK_EQ(last.what, std::string("failed"));
  CHECK(!last.partial.has_value());
  CHECK(dir.files().empty());
  CHECK(!distributor.attached());
  adapter->stop(SessionId{1});    // idempotent
  adapter->stop(SessionId{999});  // unknown session
}

OBSUNIX_TEST(recording_an_encoder_that_never_delivers_fails_after_the_timeout) {
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  RecordingOptions options;
  options.first_packet_timeout = milliseconds(300);
  auto adapter = make_recording(distributor, options);
  REQUIRE(adapter != nullptr);
  adapter->start(request(1, dir.path), events);
  REQUIRE(events.wait_final(SessionId{1}, seconds(5)));
  const auto last = events.final_of(SessionId{1});
  CHECK_EQ(last.what, std::string("failed"));
  CHECK(last.reason.message.find("nothing was recorded") != std::string::npos);
  CHECK(!last.partial.has_value());
  CHECK(dir.files().empty());
  CHECK(!distributor.attached());
}

OBSUNIX_TEST(recording_a_disk_error_mid_recording_keeps_the_file_and_reports_it_as_partial) {
  NEED_ENCODERS();
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  auto adapter = make_recording(distributor);
  REQUIRE(adapter != nullptr);

  // A file size limit makes write() fail the way a full disk does.
  std::signal(SIGXFSZ, SIG_IGN);
  rlimit old{};
  ::getrlimit(RLIMIT_FSIZE, &old);
  rlimit limit = old;
  limit.rlim_cur = 16'000;
  ::setrlimit(RLIMIT_FSIZE, &limit);

  adapter->start(request(1, dir.path), events);
  distributor.feed(fixture_packets());
  const bool final = events.wait_final(SessionId{1});
  ::setrlimit(RLIMIT_FSIZE, &old);
  REQUIRE(final);

  const auto last = events.final_of(SessionId{1});
  std::printf("    reason: %s\n", last.reason.message.c_str());
  CHECK_EQ(last.what, std::string("failed"));
  CHECK(last.reason.kind == ErrorKind::OutputFailed);
  REQUIRE(last.partial.has_value());
  CHECK(fs::exists(*last.partial));
  CHECK(fs::file_size(*last.partial) > 0);
  CHECK(!distributor.attached());
  for (const auto& e : events.entries()) CHECK(e.what != "saved");
}

OBSUNIX_TEST(recording_a_stalled_disk_never_blocks_the_source_and_fails_the_recording_locally) {
  NEED_ENCODERS();
  TempDir dir;
  Events events;
  Rig rig;
  CollectingSink stream;  // the other output
  std::atomic<int> writes{0};
  std::atomic<bool> release{false};

  RecordingOptions options;
  options.queue_limit_bytes = 64'000;  // smaller than the 12 s of encoded media below
  options.finalize_timeout = milliseconds(300);
  options.before_write = [&] {
    // The disk works for the first chunks, then stops answering.
    if (writes.fetch_add(1) > 12) {
      while (!release.load()) std::this_thread::sleep_for(milliseconds(2));
    }
  };
  auto adapter = make_recording(*rig.engine, options);
  REQUIRE(adapter != nullptr);
  rig.engine->attach(OutputKind::Streaming, stream);
  adapter->start(request(1, dir.path), events);

  // The engine keeps its pace for the whole time the disk is stalled.
  const auto began = std::chrono::steady_clock::now();
  rig.run(seconds(12));
  rig.engine->stop();  // flushes the encoder; all packets are handed to the sinks
  const auto spent = std::chrono::steady_clock::now() - began;
  std::printf("    engine ran 12 s of media in %lld ms with the disk stalled\n",
              static_cast<long long>(std::chrono::duration_cast<milliseconds>(spent).count()));
  CHECK(spent < seconds(15));

  // The other output received the whole stream.
  const auto packets = stream.packets();
  std::size_t video = 0, audio = 0;
  for (const auto& p : packets) {
    if (p.codec_config) continue;
    (p.track == TrackKind::Video ? video : audio)++;
  }
  CHECK(video >= 350);
  CHECK(audio >= 550);

  // The recording ends as a local failure that names the partial file.
  std::this_thread::sleep_for(milliseconds(600));  // longer than finalize_timeout
  release = true;
  REQUIRE(events.wait_final(SessionId{1}));
  const auto last = events.final_of(SessionId{1});
  std::printf("    reason: %s\n", last.reason.message.c_str());
  CHECK_EQ(last.what, std::string("failed"));
  REQUIRE(last.partial.has_value());
  CHECK(fs::exists(*last.partial));
  CHECK(fs::file_size(*last.partial) > 0);
}

OBSUNIX_TEST(recording_shutdown_finalizes_a_running_recording_into_a_playable_file) {
  NEED_ENCODERS();
  // Two orders the application can shut down in: the adapter first, or the engine first.
  for (const bool engine_first : {false, true}) {
    TempDir dir;
    Events events;
    Rig rig;
    auto adapter = make_recording(*rig.engine);
    REQUIRE(adapter != nullptr);
    adapter->start(request(1, dir.path), events);
    rig.run(milliseconds(1500));
    rig.make_screen_green();
    rig.run(milliseconds(1000));

    if (engine_first) rig.engine->stop();
    adapter.reset();  // no stop(): the application is closing

    const auto files = dir.files();
    REQUIRE_EQ(files.size(), std::size_t{1});
    const Probe probe = probe_file(files[0]);
    std::printf("    %s first: %zu frames, duration %.2f s\n", engine_first ? "engine" : "adapter",
                probe.frames.size(), probe.duration_s);
    CHECK(probe.opened);
    CHECK(probe.frames.size() >= 55);
    CHECK(probe.duration_s > 1.8);
    CHECK(probe.audio_rms > 0.2);
    // The core may already be gone: nothing was reported after started.
    CHECK_EQ(events.names().size(), std::size_t{1});
  }
}

OBSUNIX_TEST(recording_through_the_real_engine_starts_at_a_keyframe_and_stop_saves) {
  NEED_ENCODERS();
  TempDir dir;
  Events events;
  Rig rig;
  auto adapter = make_recording(*rig.engine);
  REQUIRE(adapter != nullptr);

  rig.run(milliseconds(300));  // preview only, nothing encoded yet
  adapter->start(request(1, dir.path), events);
  rig.run(seconds(2));
  adapter->stop(SessionId{1});  // detaches while the engine keeps running
  rig.run(milliseconds(300));
  REQUIRE(events.wait_final(SessionId{1}));
  const auto last = events.final_of(SessionId{1});
  CHECK_EQ(last.what, std::string("saved"));
  const Probe probe = probe_file(last.path);
  CHECK(probe.opened);
  CHECK(near(probe.duration_s, 2.0, 0.4));
  CHECK(probe.frames.size() >= 50);
  CHECK(probe.frames.front().pts_s < 0.1);
  CHECK(probe.frames.front().r > 200);

  // Detaching the recording left the engine usable for the next one.
  adapter->start(request(2, dir.path), events);
  rig.run(milliseconds(1200));
  adapter->stop(SessionId{2});
  REQUIRE(events.wait_final(SessionId{2}));
  CHECK_EQ(events.final_of(SessionId{2}).what, std::string("saved"));
  CHECK_EQ(dir.files().size(), std::size_t{2});
}

OBSUNIX_TEST(recording_measure_a_file_cut_off_mid_recording) {
  NEED_ENCODERS();
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  auto adapter = make_recording(distributor);
  REQUIRE(adapter != nullptr);
  adapter->start(request(1, dir.path), events);
  distributor.feed(fixture_packets());
  adapter->stop(SessionId{1});
  REQUIRE(events.wait_final(SessionId{1}));
  const auto whole = events.final_of(SessionId{1}).path;

  // What is left if the process dies: the first 60 % of the bytes.
  const auto cut = dir.path / "cut.mkv";
  {
    std::ifstream in(whole, std::ios::binary);
    std::vector<char> bytes(static_cast<std::size_t>(fs::file_size(whole) * 6 / 10));
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    std::ofstream(cut, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
  const Probe probe = probe_file(cut);
  std::printf("    cut file: opened=%d frames=%zu (of %zu) audio=%.2f s error=\"%s\"\n", probe.opened,
              probe.frames.size(), probe_file(whole).frames.size(), probe.audio_seconds, probe.error.c_str());
  CHECK(!probe.frames.empty());  // the part that was written is recoverable
  const auto recovered = recover_file(cut, dir.path);
  if (!recovered) std::printf("    recovery: %s\n", recovered.error().c_str());
  REQUIRE(recovered);
  CHECK(*recovered != cut && fs::exists(cut));
  const auto rebuilt = probe_file(*recovered);
  CHECK(rebuilt.opened && rebuilt.duration_s > 1.0);
  CHECK(rebuilt.frames.size() >= 35 && rebuilt.audio_seconds > 1.0);
}

OBSUNIX_TEST(recording_low_space_preflight_warning_and_early_finalization) {
  NEED_ENCODERS();
  TempDir dir;
  FakeDistributor distributor;
  Events events;
  std::atomic<unsigned> mib{10};
  std::atomic<std::uint64_t> warning{0};
  RecordingOptions options;
  options.available_bytes = [&](const fs::path&) { return std::uintmax_t{mib.load()} << 20; };
  options.low_space = [&](SessionId id, bool low) { warning = low ? id.value : 0; };
  auto adapter = make_recording(distributor, options);
  REQUIRE(adapter);
  adapter->start(request(1, dir.path), events);
  REQUIRE(events.wait_final(SessionId{1}));
  CHECK(events.names().size() == 1 && events.final_of(SessionId{1}).what == "failed");
  CHECK(dir.files().empty() && !distributor.attached());

  mib = 1024;
  adapter->start(request(2, dir.path), events);
  distributor.feed(fixture_packets());
  REQUIRE(wait_until([&] { return warning == 0; }));
  mib = 400;
  REQUIRE(wait_until([&] { return warning == 2; }, seconds(4)));
  CHECK(distributor.attached());
  mib = 60;
  REQUIRE(events.wait_final(SessionId{2}, seconds(5)));
  const auto end = events.final_of(SessionId{2});
  REQUIRE(end.partial.has_value());
  CHECK(end.reason.message.find("Low disk space") != std::string::npos);
  CHECK(!distributor.attached());
  const auto probe = probe_file(*end.partial);
  CHECK(probe.opened && probe.frames.size() >= 85 && probe.audio_seconds > 2.8);
}

OBSUNIX_TEST(recording_recovery_preserves_invalid_inputs_and_removes_failed_copies) {
  TempDir dir;
  const auto original = dir.path / "broken.mkv";
  std::ofstream(original) << "not a recording";
  CHECK(!recover_file(original, dir.path));
  CHECK(dir.files().size() == 1 && fs::file_size(original) == 15);
}

OBSUNIX_TEST(recording_recovery_after_process_interruption) {
  NEED_ENCODERS();
  if (const char* folder = std::getenv("OBSUNIX_TEST_CRASH_FOLDER")) {
    FakeDistributor distributor;
    Events events;
    auto adapter = make_recording(distributor);
    REQUIRE(adapter);
    adapter->start(request(1, folder), events);
    distributor.feed(fixture_packets());
    std::uintmax_t payload = 0;
    for (const auto& packet : fixture_packets()) payload += packet.data->size();
    REQUIRE(wait_until([&] {
      for (const auto& file : fs::directory_iterator(folder))
        if (file.file_size() > payload * 3 / 4) return true;
      return false;
    }, seconds(5)));
    std::raise(SIGKILL);  // no destructors, EOS, seek index or duration
    return;
  }

  TempDir dir;
  // Start with a fresh GStreamer runtime, not a fork of its running threads.
  std::string setting = "OBSUNIX_TEST_CRASH_FOLDER=" + dir.path.string();
  std::vector<char*> env;
  for (char** e = environ; *e; ++e) env.push_back(*e);
  env.push_back(setting.data());
  env.push_back(nullptr);
  char exe[] = "/proc/self/exe";
  char filter[] = "recording_recovery_after_process_interruption";
  char* args[] = {exe, filter, nullptr};
  pid_t pid;
  REQUIRE(::posix_spawn(&pid, exe, nullptr, nullptr, args, env.data()) == 0);
  int status = 0;
  REQUIRE(::waitpid(pid, &status, 0) == pid);
  REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  REQUIRE(dir.files().size() == 1);
  const auto original = dir.files().front();
  const auto bytes = fs::file_size(original);
  auto recovered = recover_file(original, dir.path);
  if (!recovered) std::printf("    recovery: %s\n", recovered.error().c_str());
  REQUIRE(recovered);
  CHECK(dir.files().size() == 2 && fs::file_size(original) == bytes);
  const auto probe = probe_file(*recovered);
  CHECK(probe.opened && probe.duration_s > 0.5);
  CHECK(probe.frames.size() > 15 && probe.audio_rms > 0.2);
}
