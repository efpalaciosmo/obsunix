#include "bootstrap.hpp"

#include <sys/wait.h>
#include <unistd.h>

#ifdef OBSUNIX_APP_HAVE_GLIB
#include <glib.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>

#include "composition.hpp"
#include "overlay_images.hpp"
#ifdef OBSUNIX_APP_HAVE_ACCOUNTS
#include "obsunix/accounts/service.hpp"
#endif
#include "scene_store.hpp"
#ifdef OBSUNIX_APP_HAVE_DEVICES
#include "obsunix/devices/devices.hpp"
#endif
#include "obsunix/obsunix.hpp"
#ifdef OBSUNIX_APP_HAVE_RECORDING
#include "obsunix/recording/recording.hpp"
#endif
#ifdef OBSUNIX_APP_HAVE_STREAMING
#include "obsunix/streaming/rtmp_streaming.hpp"
#endif
#include "studio.hpp"
#include "unavailable.hpp"
#include "usage.hpp"

#ifndef OBSUNIX_VERSION
#define OBSUNIX_VERSION "unknown"
#endif

namespace obsunix::app {
namespace {

class TextObserver final : public StateObserver {
 public:
  explicit TextObserver(std::ostream& out) : out_(out) {}
  void on_snapshot(const Snapshot& s) override { out_ << to_text(s); }
  void on_update(const Update& u) override { out_ << to_text(u) << '\n'; }

 private:
  std::ostream& out_;
};

void print_usage(std::ostream& out) {
  out << "usage: obsunix [--backends | --devices | --mic-check | --encode-check | --self-check |\n"
         "                --recover FILE | --version | --help]\n"
         "  (no option)     open the studio window\n"
         "  --recover FILE  rebuild an interrupted MKV into a new file beside it\n"
         "  --backends      show which parts of the application are built and wired\n"
         "  --devices       list the cameras and microphones this process can reach\n"
         "  --mic-check     open the default microphone for one second and count what it\n"
         "                  delivers (records nothing)\n"
         "  --encode-check  encode two seconds of a synthetic scene with the installed\n"
         "                  encoders and check the packets (needs no desktop)\n"
         "  --self-check    run the core against stand-in backends\n";
}

// Opens `folder` with the desktop's default handler without waiting for it and
// without leaving a zombie (double fork). A sandboxed build replaces this with
// the OpenURI portal (packet P8).
void open_folder(const std::filesystem::path& folder) {
  const pid_t child = ::fork();
  if (child < 0) return;
  if (child == 0) {
    if (::fork() == 0) {
      ::execlp("xdg-open", "xdg-open", folder.c_str(), static_cast<char*>(nullptr));
    }
    ::_exit(0);
  }
  ::waitpid(child, nullptr, 0);
}

// The user's Videos folder, if there is one this process can write to.
std::filesystem::path videos_folder() {
#ifdef OBSUNIX_APP_HAVE_GLIB
  const char* videos = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
  const char* home = g_get_home_dir();
  // An unset folder is reported as the home directory: not a place to default to.
  if (videos && home && std::strcmp(videos, home) != 0 && ::access(videos, W_OK) == 0) {
    return videos;
  }
#endif
  return {};
}

int run_self_check(std::ostream& out, std::ostream& err) {
  CompositionOptions options;
  options.desktop_backends = false;  // never touch the desktop
  auto app = Composition::create(std::move(options));
  Core& core = app->core();

  TextObserver printer(out);
  const auto subscription = core.subscribe(printer);

  // A request to a stand-in backend must end in a visible, explained failure.
  core.submit(SelectSource{SourceSlot::Screen, std::nullopt});
  core.pump();
  const auto source = core.snapshot().source(SourceSlot::Screen);
  int status = 0;
  if (source.status != SourceStatus::Failed || !source.reason ||
      source.reason->kind != ErrorKind::Unavailable) {
    err << "self-check failed: screen source did not report Unavailable\n";
    status = 1;
  } else {
    out << "self-check ok\n";
  }
  core.unsubscribe(subscription);
  return status;
}

using SpaceWarning = std::shared_ptr<std::atomic<SessionId>>;
CompositionOptions studio_options(SpaceWarning warning = {});

#ifdef OBSUNIX_APP_HAVE_MEDIA
// Counts what the engine delivers to an output, the way a recording adapter
// would receive it.
class CountingSink final : public PacketSink {
 public:
  void on_packet(const EncodedPacket& p) override {
    std::lock_guard lock(mu_);
    if (first_) {
      first_ = false;
      first_is_config = p.codec_config;
    }
    if (p.codec_config) {
      ++(p.track == TrackKind::Video ? video_config : audio_config);
    } else if (p.track == TrackKind::Video) {
      ++video;
      keyframes += p.keyframe;
    } else {
      ++audio;
    }
  }
  std::mutex mu_;
  bool first_ = true, first_is_config = false;
  int video_config = 0, audio_config = 0, video = 0, audio = 0, keyframes = 0;
};

// Evidence that the encoders this binary will use actually work where it runs
// (in the Flatpak sandbox: the GPU's encoder or x264enc, and AAC), without a
// desktop, a portal, or a recording adapter.
int run_encode_check(std::ostream& out, std::ostream& err) {
  auto app = Composition::create(studio_options());
  auto* engine = app->engine();
  if (!engine) {
    err << "encode-check: this build has no media engine\n";
    return 1;
  }
  const auto encoders = engine->encoder_summary();
  if (!encoders) {
    err << "encode-check: cannot encode: " << encoders.error().message << '\n';
    return 1;
  }
  out << "encoders: " << *encoders << '\n';

  // One orange frame stands in for the screen; the engine repeats it.
  const auto& cfg = engine->config();
  std::vector<std::byte> pixels(std::size_t{cfg.width} * cfg.height * 4);
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i] = std::byte{0x00};      // B
    pixels[i + 1] = std::byte{0x78};  // G
    pixels[i + 2] = std::byte{0xFF};  // R
    pixels[i + 3] = std::byte{0xFF};
  }
  VideoFrame frame;
  frame.width = cfg.width;
  frame.height = cfg.height;
  frame.format = PixelFormat::Bgra8;
  frame.planes[0] = {0, cfg.width * 4};
  frame.storage = std::make_shared<MemoryFrameStorage>(std::move(pixels));
  engine->on_video_frame(SourceSlot::Screen, SessionId{1}, frame);

  CountingSink sink;
  engine->attach(OutputKind::Recording, sink);
  std::this_thread::sleep_for(std::chrono::seconds(2));
  engine->detach(OutputKind::Recording);

  out << "composition: " << engine->compositor_summary() << '\n';
  std::lock_guard lock(sink.mu_);
  out << "headers first: " << (sink.first_is_config ? "yes" : "no")
      << ", video config: " << sink.video_config << ", audio config: " << sink.audio_config
      << "\nvideo packets: " << sink.video << " (keyframes " << sink.keyframes
      << "), audio packets: " << sink.audio << '\n';
  // 2 s at 30 fps and 1024-sample AAC frames: about 60 and 94 packets. The
  // bounds leave room for encoder start-up and a busy machine.
  const bool ok = sink.first_is_config && sink.video_config >= 1 && sink.audio_config >= 1 &&
                  sink.keyframes >= 1 && sink.video >= 30 && sink.audio >= 60;
  out << (ok ? "encode-check ok" : "encode-check FAILED") << '\n';
  return ok ? 0 : 1;
}
#else
int run_encode_check(std::ostream&, std::ostream& err) {
  err << "encode-check: this build has no media engine (GStreamer was missing at build time)\n";
  return 1;
}
#endif

#ifdef OBSUNIX_APP_HAVE_DEVICES
class NullSinks final : public VideoSink, public AudioSink {
 public:
  void on_video_frame(SourceSlot, SessionId, const VideoFrame&) override {}
  void on_audio_block(SourceSlot, SessionId, const AudioBlock& b) override {
    std::lock_guard lock(mu);
    ++blocks;
    frames += b.frame_count;
  }
  std::mutex mu;
  int blocks = 0;
  std::uint64_t frames = 0;
};

class OpenWaiter final : public CaptureEvents {
 public:
  void opened(SessionId, SourceDescriptor d) override { finish(1, "opened: " + d.label); }
  void cancelled(SessionId) override { finish(2, "cancelled"); }
  void failed(SessionId, Reason r) override { finish(2, "failed: " + r.message); }
  void lost(SessionId, Reason r) override { finish(2, "lost: " + r.message); }
  int wait(std::chrono::seconds limit, std::string& what) {
    for (auto end = std::chrono::steady_clock::now() + limit; std::chrono::steady_clock::now() < end;) {
      {
        std::lock_guard lock(mu_);
        if (state_ != 0) {
          what = what_;
          return state_;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return 0;
  }

 private:
  void finish(int state, std::string what) {
    std::lock_guard lock(mu_);
    state_ = state;
    what_ = std::move(what);
  }
  std::mutex mu_;
  int state_ = 0;
  std::string what_;
};

int run_devices(std::ostream& out, std::ostream&) {
  SteadyClock clock;
  NullSinks sinks;
  auto mic = devices::make_desktop_microphone_adapter(sinks, clock);
  auto cam = devices::make_desktop_camera_adapter(sinks, clock);
  const auto mics = mic->list_sources(SourceSlot::Microphone);
  out << "microphones: " << mics.size() << '\n';
  for (const auto& d : mics) out << "  " << d.label << "  [" << d.device_id << "]\n";
  // The camera list is the portal's answer: a single entry until the user has
  // granted access (opening it is what asks).
  const auto cams = cam->list_sources(SourceSlot::Camera);
  out << "cameras: " << cams.size() << '\n';
  for (const auto& d : cams) out << "  " << d.label << "  [" << d.device_id << "]\n";
  auto system = devices::make_desktop_system_audio_adapter(sinks, clock);
  const auto outputs = system->list_sources(SourceSlot::SystemAudio);
  out << "system audio outputs: " << outputs.size() << '\n';
  for (const auto& d : outputs) out << "  " << d.label << "  [" << d.device_id << "]\n";
  return 0;
}

int run_mic_check(std::ostream& out, std::ostream& err) {
  SteadyClock clock;
  NullSinks sinks;
  auto mic = devices::make_desktop_microphone_adapter(sinks, clock);
  OpenWaiter waiter;
  mic->open(OpenRequest{SourceSlot::Microphone, SessionId{1}, std::nullopt}, waiter);
  std::string what;
  if (waiter.wait(std::chrono::seconds(5), what) != 1) {
    err << "mic-check: " << (what.empty() ? "timed out opening the microphone" : what) << '\n';
    mic->close(SessionId{1});
    return 1;
  }
  std::this_thread::sleep_for(std::chrono::seconds(1));
  int blocks;
  std::uint64_t frames;
  {
    std::lock_guard lock(sinks.mu);
    blocks = sinks.blocks;
    frames = sinks.frames;
  }
  mic->close(SessionId{1});
  out << what << "\naudio in 1 s: " << blocks << " blocks, " << frames << " frames\n";
  const bool ok = frames >= 24000;  // half the nominal 48000 leaves room for start-up
  out << (ok ? "mic-check ok" : "mic-check FAILED") << '\n';
  return ok ? 0 : 1;
}
#else
int run_devices(std::ostream&, std::ostream& err) {
  err << "devices: this build has no device support (libpipewire was missing)\n";
  return 1;
}
int run_mic_check(std::ostream&, std::ostream& err) {
  err << "mic-check: this build has no device support (libpipewire was missing)\n";
  return 1;
}
#endif

CompositionOptions studio_options([[maybe_unused]] SpaceWarning warning) {
  CompositionOptions options;
  if (const char* encoder = std::getenv("OBSUNIX_VIDEO_ENCODER")) {
    options.media_config.video_encoder = encoder;
  }
  // OBSUNIX_GPU=0 composes and encodes in software, for a driver that misbehaves.
  if (const char* gpu = std::getenv("OBSUNIX_GPU"); gpu && std::string_view(gpu) == "0") {
    options.media_config.use_gpu = false;
  }
#ifdef OBSUNIX_APP_HAVE_RECORDING
  options.make_recording = [warning](PacketDistributor& distributor) -> std::unique_ptr<RecordingAdapter> {
    std::string error;
    recording::RecordingOptions settings;
    if (warning) {
      settings.low_space = [warning](SessionId session, bool low) {
        warning->store(low ? session : SessionId{});
      };
    }
    auto adapter = recording::make_recording(distributor, std::move(settings), &error);
    if (adapter) return adapter;
    return std::make_unique<UnavailableRecording>(std::move(error));
  };
#endif
#ifdef OBSUNIX_APP_HAVE_STREAMING
  options.make_streaming = [](PacketDistributor& distributor) {
    return streaming::make_rtmp_streaming(distributor);
  };
#endif
  // OBSUNIX_CAMERA_FLIP=1 mirrors the camera image. In the installed app,
  // this can be set with flatpak override --env=.
  const char* flip = std::getenv("OBSUNIX_CAMERA_FLIP");
  options.camera_flip_horizontal = flip && std::strcmp(flip, "0") != 0 && *flip != '\0';
  return options;
}

int run_backends(std::ostream& out) {
  auto app = Composition::create(studio_options());
  for (const auto& line : app->describe()) out << line << '\n';
  out << "studio window: "
      << (ui::studio_window_available() ? "built"
                                        : "NOT built (Wayland/EGL development files missing)")
      << '\n';
  return 0;
}

int run_studio_window(std::ostream& err) {
  if (!ui::studio_window_available()) {
    err << "obsunix: this build has no studio window (Wayland/EGL development files were "
           "missing). Run `obsunix --backends` to see what is built.\n";
    return 1;
  }
  auto warning = std::make_shared<std::atomic<SessionId>>();
  auto options = studio_options(warning);
  options.scene_file = default_scene_file();  // only the window touches saved scenes
  options.settings_file = default_settings_file();
  options.keys = make_secret_key_store();
  options.recording_folder = videos_folder();
  const bool has_keys = static_cast<bool>(options.keys);
  const auto parent_window = std::make_shared<ParentWindow>();
  options.parent_window = parent_window;
  auto app = Composition::create(std::move(options));
  app->set_fault_observer([&err](const Reason& reason) {
    err << "obsunix: encoding stopped: " << reason.message << '\n';
  });

  ui::StudioConfig config;
#ifdef OBSUNIX_APP_HAVE_RECORDING
  config.hooks.low_space_session = [warning] { return warning->load(); };
  config.recover = recording::recover_file;
#endif
  config.hooks.open_folder = open_folder;
  config.hooks.usage = [&app, meter = std::make_shared<UsageMeter>(std::thread::hardware_concurrency())] {
    auto reading = read_process_usage();
    bool filter_failed = false;
#ifdef OBSUNIX_APP_HAVE_MEDIA
    if (const auto* engine = app->engine()) {
      const auto stats = engine->stats();
      for (std::size_t c = 0; c < stats.canvases.size(); ++c) {
        if (stats.canvases[c].encoder_running) reading.video_bytes[c] = stats.canvases[c].video_bytes;
      }
      reading.audio_bytes = stats.audio_bytes;
      filter_failed = stats.audio.filter_failed;
    }
#endif
    auto usage = meter->add(std::move(reading));
    usage.mic_filter_failed = filter_failed;
    return usage;
  };
  // The sandbox sees only the Videos folder and what the portal grants, so a
  // typed path could land in a temporary filesystem and be lost.
  config.hooks.typed_location = ::access("/.flatpak-info", F_OK) != 0;
  config.hooks.keys_saved = has_keys;
  config.hooks.import_image = [folder = default_overlay_folder()](const std::filesystem::path& file) {
    return import_overlay_image(file, folder);
  };
#ifdef OBSUNIX_APP_HAVE_ACCOUNTS
  accounts::Dependencies network;
  network.http = accounts::make_http_client("OBSUnix/" OBSUNIX_VERSION);
  network.twitch_chat = accounts::twitch_chat_factory();
  network.secrets = make_account_secret_store();
  network.config_file = accounts::default_accounts_file();
  // Declared before the window runs, so it outlives the controller.
  const auto platforms = accounts::make_accounts(std::move(network));
  platforms->restore();
  config.hooks.accounts = platforms.get();
  config.hooks.open_uri = [](const std::string& url) {
    if (url.starts_with("https://")) open_folder(url);  // xdg-open takes either
  };
#endif
  config.mic_level = [&app] { return app->mic_level(); };
  config.system_level = [&app] { return app->system_level(); };
  config.vertical_preview = &app->vertical_preview();
  config.parent_window = parent_window.get();
  const auto exit = ui::run_studio(app->core(), app->clock(), app->preview(), config);
  if (!exit.ok) {
    err << "obsunix: " << exit.error << '\n';
    return 1;
  }
  return 0;
}

}  // namespace

int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err) {
  if (argc >= 2 && !std::strcmp(argv[1], "--recover")) {
    if (argc != 3) {
      err << "usage: obsunix --recover FILE\n";
      return 2;
    }
#ifdef OBSUNIX_APP_HAVE_RECORDING
    const std::filesystem::path input(argv[2]);
    const auto saved = recording::recover_file(input, input.has_parent_path() ? input.parent_path() : ".");
    if (saved) {
      out << "Recovered to " << saved->string() << '\n';
      return 0;
    }
    err << "Recovery failed: " << saved.error() << '\n';
#else
    err << "This build has no recording support.\n";
#endif
    return 1;
  }
  enum class Mode { Studio, Backends, Devices, MicCheck, EncodeCheck, SelfCheck } mode = Mode::Studio;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--version")) {
      out << "obsunix " << OBSUNIX_VERSION << " (" << kContractRevision << ")\n";
      return 0;
    }
    if (!std::strcmp(argv[i], "--help")) {
      print_usage(out);
      return 0;
    }
    if (!std::strcmp(argv[i], "--self-check")) {
      mode = Mode::SelfCheck;
    } else if (!std::strcmp(argv[i], "--backends")) {
      mode = Mode::Backends;
    } else if (!std::strcmp(argv[i], "--devices")) {
      mode = Mode::Devices;
    } else if (!std::strcmp(argv[i], "--mic-check")) {
      mode = Mode::MicCheck;
    } else if (!std::strcmp(argv[i], "--encode-check")) {
      mode = Mode::EncodeCheck;
    } else {
      err << "obsunix: unknown option '" << argv[i] << "'\n";
      print_usage(err);
      return 2;
    }
  }
  switch (mode) {
    case Mode::SelfCheck: return run_self_check(out, err);
    case Mode::Backends: return run_backends(out);
    case Mode::Devices: return run_devices(out, err);
    case Mode::MicCheck: return run_mic_check(out, err);
    case Mode::EncodeCheck: return run_encode_check(out, err);
    case Mode::Studio: return run_studio_window(err);
  }
  return 2;
}

}  // namespace obsunix::app
