#include "composition.hpp"

#include <mutex>

#include "obsunix/screencast/screencast.hpp"
#include "obsunix/screencast/screencast_adapter.hpp"
#include "output_guard.hpp"
#include "source_feed.hpp"
#include "unavailable.hpp"

#ifdef OBSUNIX_APP_HAVE_MEDIA
#include "obsunix/media/core_binder.hpp"
#endif

namespace obsunix::app {

struct Composition::Impl {
  CompositionOptions options;
  SteadyClock own_clock;
  Clock* clock = nullptr;
  PreviewMailbox preview;
  std::vector<std::string> notes;  // describe(): lines fixed at construction

#ifdef OBSUNIX_APP_HAVE_MEDIA
  std::unique_ptr<media::MediaEngine> engine;
  std::unique_ptr<media::CoreMediaBinder> binder;
#endif
  std::unique_ptr<SourceFeed> feed;

  std::unique_ptr<CaptureAdapter> screen;
  std::unique_ptr<CaptureAdapter> camera;
  std::unique_ptr<CaptureAdapter> microphone;
  std::unique_ptr<RecordingAdapter> recording;
  std::unique_ptr<StreamingAdapter> streaming;
  std::unique_ptr<GuardedRecording> guarded_recording;
  std::unique_ptr<GuardedStreaming> guarded_streaming;

  std::unique_ptr<Core> core;  // last member: destroyed first, adapters still alive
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

  void on_fault(const Reason& reason) {
    // Each output fails locally; the adapters were told to stop.
    if (guarded_recording) guarded_recording->fault(reason);
    if (guarded_streaming) guarded_streaming->fault(reason);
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
    auto engine = media::MediaEngine::create(o.media_config, *m.clock, m.preview);
    if (engine) {
      m.engine = std::move(*engine);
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
    m.screen = screencast::make_screencast_adapter(std::move(deps));
  } else {
    m.screen = screencast::make_desktop_screencast_adapter(m.feed.get(), *m.clock);
  }

  auto capture_or_stub = [&](auto& factory, const char* what) -> std::unique_ptr<CaptureAdapter> {
    if (o.desktop_backends && factory) return factory(*m.feed, *m.feed);
    return std::make_unique<UnavailableCapture>(std::string(what) +
                                                " capture is not integrated in this build");
  };
  m.camera = capture_or_stub(o.make_camera, "Camera");
  m.microphone = capture_or_stub(o.make_microphone, "Microphone");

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
  m.core = std::make_unique<Core>(
      CoreAdapters{*m.screen, *m.camera, *m.microphone, *recording, *streaming}, *m.clock);
#ifdef OBSUNIX_APP_HAVE_MEDIA
  if (m.engine) {
    // The binder activates sources in the engine; the feed replays after it.
    m.binder = std::make_unique<media::CoreMediaBinder>(*m.engine);
    m.binder_subscription = m.core->subscribe(*m.binder);
    m.engine->set_fault_handler([impl = &m](const Reason& r) { impl->on_fault(r); });
    m.engine->start();
  }
#endif
  m.feed_subscription = m.core->subscribe(*m.feed);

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
    m.notes.push_back(o.make_camera ? "camera: integrated"
                                    : "camera: not integrated (packet P2 is missing)");
    m.notes.push_back(o.make_microphone ? "microphone: integrated"
                                        : "microphone: not integrated (packet P2 is missing)");
    m.notes.push_back(o.make_recording ? "recording: integrated"
                                       : "recording: not integrated (packet P4 is missing)");
    m.notes.push_back(o.make_streaming ? "streaming: integrated"
                                       : "streaming: not integrated (packet P5 is missing)");
  }

  return std::unique_ptr<Composition>(new Composition(std::move(impl)));
}

Composition::~Composition() {
  auto& m = *impl_;
  // Order matters (see Core::shutdown): sessions are closed while the adapters
  // exist, so nothing reports to a destroyed core; the engine is quiet before
  // the outputs' sinks go away.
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
}

Core& Composition::core() { return *impl_->core; }
Clock& Composition::clock() { return *impl_->clock; }
PreviewMailbox& Composition::preview() { return impl_->preview; }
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
