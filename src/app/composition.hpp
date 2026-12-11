#pragma once

// The application's composition root (packet P7): builds the core, the media
// engine, and every adapter, and connects them. The bootstrap, the self-check,
// and the integration tests all build the application through this one place.
//
//   capture adapters --frames--> SourceFeed --> MediaEngine --preview--> PreviewMailbox --> studio
//         |  opened/lost events                    ^  |  packets
//         v                                        |  v
//        Core <-- state --> CoreMediaBinder --------+  recording / streaming adapters
//
// Threading: the caller pumps the core (run_studio() does it on its thread).
// Everything else runs on the adapters' and the engine's own threads.

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/core.hpp"
#include "obsunix/media.hpp"
#include "obsunix/media/engine.hpp"
#include "obsunix/parent_window.hpp"
#include "obsunix/preview.hpp"
#include "obsunix/screencast/portal.hpp"
#include "obsunix/screencast/stream_receiver.hpp"
#include "settings_store.hpp"

namespace obsunix::app {

struct CompositionOptions {
  // false: every backend is an "unavailable" stand-in and no media engine runs.
  // Used by --self-check, which must not touch the desktop.
  bool desktop_backends = true;

  // false: the camera and microphone are "unavailable" stand-ins even with
  // desktop_backends, unless a factory below supplies them. For tests that
  // inject their own screen backend and must not open real devices.
  bool desktop_devices = true;

  // Mirror the desktop camera's picture left to right, for a camera that
  // delivers a mirrored image. Ignored for an injected camera factory.
  bool camera_flip_horizontal = false;

  // Run the media engine (only when it is built into this binary).
  bool media = true;
  media::MediaConfig media_config;

  // Where scenes are loaded from and saved to. Empty: they are not persisted.
  std::filesystem::path scene_file;

  // Where video settings, the recording folder and the destinations are kept.
  // Empty: they are not persisted. `keys` holds the stream keys (null: they are
  // typed again each time), and `recording_folder` is used until one is chosen.
  std::filesystem::path settings_file;
  std::shared_ptr<KeyStore> keys;
  std::filesystem::path recording_folder;

  // The studio window, for the screen picker to attach to. Null: no parent.
  std::shared_ptr<ParentWindow> parent_window;

  // The media clock. Null: a SteadyClock owned by the composition.
  Clock* clock = nullptr;

  // Replace the portal and PipeWire parts of the screen adapter (tests, or a
  // build that supplies its own). Both must be set together.
  std::shared_ptr<screencast::PortalClient> portal;
  std::shared_ptr<screencast::StreamReceiverFactory> receivers;

  // Where the remaining packets plug in. Each factory runs once, after the
  // media engine exists, and receives what the adapter needs from it.
  //   P2: camera and microphone: video/audio sinks to deliver into. Left unset,
  //       the desktop's devices (devices::make_desktop_*_adapter) are used.
  //   P4/P5: recording and streaming: the engine as PacketDistributor.
  // An unset factory leaves an "unavailable" stand-in that says which packet is
  // missing. Output adapters are wrapped by the encoder guard (output_guard.hpp).
  std::function<std::unique_ptr<CaptureAdapter>(VideoSink&, AudioSink&)> make_camera;
  std::function<std::unique_ptr<CaptureAdapter>(VideoSink&, AudioSink&)> make_microphone;
  std::function<std::unique_ptr<CaptureAdapter>(VideoSink&, AudioSink&)> make_system_audio;
  std::function<std::unique_ptr<RecordingAdapter>(PacketDistributor&)> make_recording;
  std::function<std::unique_ptr<StreamingAdapter>(PacketDistributor&)> make_streaming;
};

class Composition {
 public:
  static std::unique_ptr<Composition> create(CompositionOptions options);

  // Closes every capture session, stops the engine, then releases the adapters.
  // Stop active outputs first and wait for Snapshot::outputs_idle().
  ~Composition();
  Composition(const Composition&) = delete;
  Composition& operator=(const Composition&) = delete;

  Core& core();
  Clock& clock();
  PreviewMailbox& preview();  // horizontal canvas
  PreviewMailbox& vertical_preview();

  // The microphone's input level in 0..1 for the studio's meter, or empty when
  // no microphone is open (or the adapter has no level). Cheap; call it from
  // the UI thread while drawing.
  std::optional<float> mic_level() const;
  // The same for the system audio.
  std::optional<float> system_level() const;

  // Null when this binary has no media engine or it could not start.
  media::MediaEngine* engine();

  // One line per part of the application: what is wired in, and what is not and
  // why. Printed by --backends.
  std::vector<std::string> describe() const;

  // Fires (from an engine thread) when the encoder fails; outputs have already
  // been failed by then. Optional, for logging.
  void set_fault_observer(std::function<void(const Reason&)> observer);

 private:
  struct Impl;
  explicit Composition(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::app
