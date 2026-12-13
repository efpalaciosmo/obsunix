#include "composition.hpp"

#include <atomic>
#include <mutex>

#ifdef OBSUNIX_APP_HAVE_DEVICES
#include "obsunix/devices/devices.hpp"
#endif
#include "obsunix/screencast/screencast.hpp"
#include "obsunix/screencast/screencast_adapter.hpp"
#include "output_guard.hpp"
#include "scene_store.hpp"
#include "source_feed.hpp"
#include "unavailable.hpp"

#ifdef OBSUNIX_APP_HAVE_MEDIA
#include "obsunix/media/core_binder.hpp"
#endif
#ifdef OBSUNIX_APP_HAVE_OVERLAYS
#include "obsunix/media/overlay_raster.hpp"
#endif

namespace obsunix::app {
namespace {

// Pace active screen shares at the frame rate the video settings can use.
class CaptureRate final : public StateObserver {
 public:
  void on_snapshot(const Snapshot& snapshot) override { set(snapshot.video); }
  void on_update(const Update& update) override {
    if (const auto* video = std::get_if<VideoChanged>(&update.event)) set(video->settings);
  }
  const std::shared_ptr<std::atomic<std::uint32_t>>& value() const { return value_; }

 private:
  void set(const VideoSettings& video) { value_->store(video.fps > 30 ? 60 : 30); }
  std::shared_ptr<std::atomic<std::uint32_t>> value_ =
      std::make_shared<std::atomic<std::uint32_t>>(30);
};

}  // namespace

struct Composition::Impl {
  CompositionOptions options;
  SteadyClock own_clock;
  Clock* clock = nullptr;
  PreviewMailbox preview;
  PreviewMailbox vertical_preview;
  std::vector<std::string> notes;  // describe(): lines fixed at construction

#ifdef OBSUNIX_APP_HAVE_MEDIA
  std::unique_ptr<media::MediaEngine> engine;
  std::unique_ptr<media::CoreMediaBinder> binder;
#endif
  std::unique_ptr<SourceFeed> feed;
  std::unique_ptr<SceneStore> scene_store;
  CaptureRate capture_rate;

  std::unique_ptr<CaptureAdapter> screen;
  std::unique_ptr<CaptureAdapter> camera;
  std::unique_ptr<CaptureAdapter> microphone;
  std::unique_ptr<CaptureAdapter> system_audio;
  std::function<std::optional<float>()> system_level;
  std::function<std::optional<float>()> mic_level;  // set when the microphone has a level
  std::unique_ptr<RecordingAdapter> recording;
  std::unique_ptr<StreamingAdapter> streaming;
  std::unique_ptr<GuardedRecording> guarded_recording;
  std::unique_ptr<GuardedStreaming> guarded_streaming;

  std::unique_ptr<Core> core;  // destroyed before the adapters it uses
  std::unique_ptr<SettingsStore> settings_store;  // and after the store following it
  SubscriptionId binder_subscription;
  SubscriptionId feed_subscription;

  std::mutex fault_mu;
  std::function<void(const Reason&)> fault_observer;

  media::MediaEngine* engine_ptr() {
#ifdef OBSUNIX_APP_HAVE_MEDIA
    return engine.get();
#else
    return nullptr;
#endif
  }

  void on_fault(const Reason& reason, std::optional<CanvasId> canvas) {
    // Each output fails locally; the adapters were told to stop. The recording
    // uses the horizontal canvas.
    if (guarded_recording && canvas != CanvasId::Vertical) guarded_recording->fault(reason);
    if (guarded_streaming) guarded_streaming->fault(reason, canvas);
    std::function<void(const Reason&)> observer;
    {
      std::lock_guard lock(fault_mu);
      observer = fault_observer;
    }
    if (observer) observer(reason);
  }
};

Composition::Composition(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<Composition> Composition::create(CompositionOptions options) {
  auto impl = std::make_unique<Impl>();
  auto& m = *impl;
  m.options = std::move(options);
  const auto& o = m.options;
  m.clock = o.clock ? o.clock : &m.own_clock;

  // ---- media engine --------------------------------------------------------
  VideoSink* video_sink = nullptr;
  AudioSink* audio_sink = nullptr;
  PacketDistributor* distributor = nullptr;
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (o.desktop_backends && o.media) {
    auto engine = media::MediaEngine::create(o.media_config, *m.clock, m.preview,
                                             &m.vertical_preview);
    if (engine) {
      m.engine = std::move(*engine);
#ifdef OBSUNIX_APP_HAVE_OVERLAYS
      m.engine->set_overlay_rasterizer(media::make_overlay_rasterizer());
#else
      m.notes.push_back("overlays: not drawn (pangocairo was missing)");
#endif
      video_sink = m.engine.get();
      audio_sink = m.engine.get();
      distributor = m.engine.get();
    } else {
      m.notes.push_back("media engine: failed to start: " + engine.error().message);
    }
  }
#else
  if (o.desktop_backends && o.media) {
    m.notes.push_back("media engine: not built (GStreamer 1.22 development files were missing)");
  }
#endif

  m.feed = std::make_unique<SourceFeed>(video_sink, audio_sink);

  // ---- capture adapters ----------------------------------------------------
  if (!o.desktop_backends) {
    m.screen = std::make_unique<UnavailableCapture>();
  } else if (o.portal || o.receivers) {
    screencast::ScreenCastDeps deps;
    deps.portal = o.portal;
    deps.receivers = o.receivers;
    deps.sink = m.feed.get();
    if (o.parent_window) deps.parent_window = [parent = o.parent_window] { return parent->get(); };
    m.screen = screencast::make_screencast_adapter(std::move(deps));
  } else {
    std::function<std::string()> parent;
    if (o.parent_window) parent = [parent = o.parent_window] { return parent->get(); };
    std::function<bool()> direct;
#ifdef OBSUNIX_APP_HAVE_MEDIA
    // The engine outlives the capture adapter, which asks it per frame.
    if (auto* engine = m.engine.get()) direct = [engine] { return engine->reads_dmabuf(); };
#endif
    m.screen = screencast::make_desktop_screencast_adapter(m.feed.get(), *m.clock,
                                                           m.capture_rate.value(), parent, direct);
  }

  auto stub = [&](const char* what) -> std::unique_ptr<CaptureAdapter> {
    return std::make_unique<UnavailableCapture>(std::string(what) +
                                                " capture is not integrated in this build");
  };
  // A factory wins; otherwise the desktop's own device (P2) when it is built
  // and allowed; otherwise a stand-in that says why.
  auto make_capture = [&](auto& factory, SourceSlot slot,
                          const char* what) -> std::unique_ptr<CaptureAdapter> {
    if (!o.desktop_backends) return stub(what);
    if (factory) return factory(*m.feed, *m.feed);
#ifdef OBSUNIX_APP_HAVE_DEVICES
    if (o.desktop_devices) {
      if (slot == SourceSlot::Microphone) {
        return devices::make_desktop_microphone_adapter(*m.feed, *m.clock);
      }
      if (slot == SourceSlot::SystemAudio) {
        return devices::make_desktop_system_audio_adapter(*m.feed, *m.clock);
      }
      return devices::make_desktop_camera_adapter(
          *m.feed, *m.clock, devices::CameraOptions{o.camera_flip_horizontal});
    }
#else
    (void)slot;
#endif
    return stub(what);
  };
  m.camera = make_capture(o.make_camera, SourceSlot::Camera, "Camera");
  m.microphone = make_capture(o.make_microphone, SourceSlot::Microphone, "Microphone");
  m.system_audio = make_capture(o.make_system_audio, SourceSlot::SystemAudio, "System audio");
#ifdef OBSUNIX_APP_HAVE_DEVICES
  // Any P2 adapter, built here or injected, can report the input level.
  if (auto* mic = dynamic_cast<devices::DeviceAdapter*>(m.microphone.get())) {
    m.mic_level = [mic] { return mic->level(); };
  }
  if (auto* system = dynamic_cast<devices::DeviceAdapter*>(m.system_audio.get())) {
    m.system_level = [system] { return system->level(); };
  }
#endif

  // ---- output adapters, guarded by the encoder ------------------------------
  EncoderCheck check = [impl = &m]() -> std::expected<std::string, Reason> {
    if (auto* e = impl->engine_ptr()) return e->encoder_summary();
    return std::unexpected(
        Reason{ErrorKind::Unavailable, "No media engine is running, so nothing can be encoded"});
  };
  RecordingAdapter* recording = nullptr;
  StreamingAdapter* streaming = nullptr;
  if (distributor && o.make_recording) {
    m.recording = o.make_recording(*distributor);
    m.guarded_recording = std::make_unique<GuardedRecording>(*m.recording, check);
    recording = m.guarded_recording.get();
  } else {
    m.recording = std::make_unique<UnavailableRecording>(
        "Recording is not integrated in this build (packet P4 is missing)");
    recording = m.recording.get();
  }
  if (distributor && o.make_streaming) {
    m.streaming = o.make_streaming(*distributor);
    m.guarded_streaming = std::make_unique<GuardedStreaming>(*m.streaming, check);
    streaming = m.guarded_streaming.get();
  } else {
    m.streaming = std::make_unique<UnavailableStreaming>(
        "Streaming is not integrated in this build (packet P5 is missing)");
    streaming = m.streaming.get();
  }

  // ---- core and state observers ---------------------------------------------
  SavedScenes saved;
  if (!o.scene_file.empty()) saved = load_scenes(o.scene_file);
  m.core = std::make_unique<Core>(
      CoreAdapters{*m.screen, *m.camera, *m.microphone, *recording, *streaming,
                   m.system_audio.get()},
      *m.clock,
      std::move(saved.scenes), saved.active);
  if (!o.scene_file.empty()) {
    m.scene_store = std::make_unique<SceneStore>(o.scene_file);
    m.core->subscribe(*m.scene_store);  // lives as long as the core
  }
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (m.engine) {
    // The binder activates sources in the engine; the feed replays after it.
    m.binder = std::make_unique<media::CoreMediaBinder>(*m.engine);
    m.binder_subscription = m.core->subscribe(*m.binder);
    m.engine->set_fault_handler(
        [impl = &m](const Reason& r, std::optional<CanvasId> c) { impl->on_fault(r, c); });
    m.engine->start();
  }
#endif
  m.feed_subscription = m.core->subscribe(*m.feed);
  m.core->subscribe(m.capture_rate);  // lives as long as the core
  if (!o.settings_file.empty()) {
    // After the engine's binder, which applies the restored video settings.
    m.settings_store = std::make_unique<SettingsStore>(*m.core, o.settings_file, o.keys);
    m.settings_store->restore(o.recording_folder);
  } else if (!o.recording_folder.empty()) {
    m.core->submit(SetRecordingLocation{o.recording_folder});
    m.core->pump();
  }

  // ---- what is wired, for --backends ------------------------------------------
  if (!o.desktop_backends) {
    m.notes.push_back("screen capture: stand-in (desktop backends disabled)");
  } else if (o.portal || o.receivers) {
    m.notes.push_back("screen capture: injected portal and stream backends");
  } else {
    const auto support = screencast::backend_support();
    m.notes.push_back(std::string("screen capture: portal ") +
                      (support.portal ? "built" : "NOT built (GIO missing)") + ", PipeWire " +
                      (support.pipewire ? "built" : "NOT built (libpipewire missing)"));
  }
  if (o.desktop_backends) {
    auto device_note = [&](const char* what, bool injected) {
      if (injected) return std::string(what) + ": integrated (injected)";
#ifdef OBSUNIX_APP_HAVE_DEVICES
      if (o.desktop_devices) {
        const auto support = devices::backend_support();
        return std::string(what) + ": PipeWire " + (support.pipewire ? "built" : "NOT built") +
               ", camera portal " + (support.portal ? "built" : "NOT built (GIO missing)");
      }
#endif
      return std::string(what) + ": stand-in (device backends disabled or not built)";
    };
    m.notes.push_back(device_note("camera", static_cast<bool>(o.make_camera)));
    m.notes.push_back(device_note("microphone", static_cast<bool>(o.make_microphone)));
    m.notes.push_back(device_note("system audio", static_cast<bool>(o.make_system_audio)));
    m.notes.push_back(o.make_recording ? "recording: integrated"
                                       : "recording: not integrated (packet P4 is missing)");
    m.notes.push_back(o.make_streaming ? "streaming: integrated"
                                       : "streaming: not integrated (packet P5 is missing)");
  }

  return std::unique_ptr<Composition>(new Composition(std::move(impl)));
}

std::optional<float> Composition::mic_level() const {
  const auto input = impl_->mic_level ? impl_->mic_level() : std::nullopt;
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (input && impl_->engine) {
    if (auto filtered = impl_->engine->filtered_mic_level()) return filtered;
  }
#endif
  return input;
}

std::optional<float> Composition::system_level() const {
  return impl_->system_level ? impl_->system_level() : std::nullopt;
}

Composition::~Composition() {
  auto& m = *impl_;
  // Order matters (see Core::shutdown): sessions are closed while the adapters
  // exist, so nothing reports to a destroyed core; the engine is quiet before
  // the outputs' sinks go away.
  m.settings_store.reset();  // before shutdown: what it saved is what the user left
  m.core->unsubscribe(m.feed_subscription);
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (m.engine) {
    m.core->unsubscribe(m.binder_subscription);
    m.engine->set_fault_handler({});
  }
#endif
  m.core->shutdown();
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (m.engine) m.engine->stop();
#endif
  // Keep the guards and core alive until the adapters have joined their
  // workers. A pending output can still report a terminal event on exit.
  m.streaming.reset();
  m.recording.reset();
}

Core& Composition::core() { return *impl_->core; }
Clock& Composition::clock() { return *impl_->clock; }
PreviewMailbox& Composition::preview() { return impl_->preview; }
PreviewMailbox& Composition::vertical_preview() { return impl_->vertical_preview; }
media::MediaEngine* Composition::engine() { return impl_->engine_ptr(); }

void Composition::set_fault_observer(std::function<void(const Reason&)> observer) {
  std::lock_guard lock(impl_->fault_mu);
  impl_->fault_observer = std::move(observer);
}

std::vector<std::string> Composition::describe() const {
  std::vector<std::string> lines;
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (impl_->engine) {
    const auto encoder = impl_->engine->encoder_summary();
    lines.push_back(encoder ? "media engine: running, encoders: " + *encoder
                            : "media engine: running, preview only (cannot encode: " +
                                  encoder.error().message + ")");
  }
#endif
  lines.insert(lines.end(), impl_->notes.begin(), impl_->notes.end());
  return lines;
}

}  // namespace obsunix::app
