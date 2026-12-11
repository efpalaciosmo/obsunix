#pragma once

// Interfaces implemented by platform, device, media, and output modules. They
// carry application values only: D-Bus proxies, PipeWire handles, GStreamer
// objects, and Wayland/EGL handles stay inside the module that owns them.
//
// Threading: the core calls adapter methods from its single core thread and
// expects them to return quickly. Adapters report results by calling the
// *Events interfaces the core passes in; those calls are thread-safe and only
// enqueue, so an adapter may call them from any thread, including from inside
// the method that is being serviced. Adapters must stop calling an Events
// object before the Core that owns it is destroyed.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "obsunix/ids.hpp"
#include "obsunix/media.hpp"
#include "obsunix/types.hpp"

namespace obsunix {

// ------------------------------------------------------------- capture ----

struct OpenRequest {
  SourceSlot slot = SourceSlot::Screen;
  SessionId session;
  // Camera and microphone: the device to open (always set).
  // Screen: unset means "show the desktop picker"; the portal decides the node.
  std::optional<std::string> device_id;
};

// Results of CaptureAdapter::open and of an open capture session.
class CaptureEvents {
 public:
  virtual ~CaptureEvents() = default;
  // The source is open and delivering frames or blocks for `session`.
  virtual void opened(SessionId session, SourceDescriptor descriptor) = 0;
  // The user dismissed the picker or prompt for a pending open.
  virtual void cancelled(SessionId session) = 0;
  // The open failed (kind PermissionDenied, Unavailable, ...) or an open
  // capture failed in a way that is not a loss of the input.
  virtual void failed(SessionId session, Reason reason) = 0;
  // An open capture ended because the input went away (window closed, device
  // unplugged, share revoked).
  virtual void lost(SessionId session, Reason reason) = 0;
};

class CaptureAdapter {
 public:
  virtual ~CaptureAdapter() = default;

  // Synchronous, quick enumeration of selectable sources for `slot`. May return
  // a cached list. A screen adapter that relies on the portal picker returns
  // an empty list.
  virtual std::vector<SourceDescriptor> list_sources(SourceSlot slot) = 0;

  // Begins opening a source. Completion is reported through `events`, which
  // stays valid until the session ends. Never blocks on user interaction.
  virtual void open(const OpenRequest& request, CaptureEvents& events) = 0;

  // Cancels a pending open or releases an open capture. Idempotent: closing an
  // unknown or already closed session is a no-op. After close the adapter
  // reports nothing further for that session and releases every resource
  // (descriptors, streams, devices).
  virtual void close(SessionId session) = 0;
};

// ----------------------------------------------------------- recording ----

struct RecordingRequest {
  SessionId session;
  std::filesystem::path location;  // authorized directory chosen by the user
};

class RecordingEvents {
 public:
  virtual ~RecordingEvents() = default;
  // The file is open and accepting packets.
  virtual void started(SessionId session) = 0;
  // Emitted only after the file finalized successfully.
  virtual void saved(SessionId session, std::filesystem::path path) = 0;
  // Open, write, or finalization failed. `partial_path` names a file that
  // exists but is not a completed recording.
  virtual void failed(SessionId session, Reason reason,
                      std::optional<std::filesystem::path> partial_path) = 0;
};

class RecordingAdapter {
 public:
  virtual ~RecordingAdapter() = default;
  // Opens a distinct file under request.location. Completion via `events`.
  virtual void start(const RecordingRequest& request, RecordingEvents& events) = 0;
  // Stops intake, drains or drops its queue, finalizes, then reports saved or
  // failed. Idempotent for unknown sessions.
  virtual void stop(SessionId session) = 0;
};

// ----------------------------------------------------------- streaming ----

struct StreamRequest {
  SessionId session;
  std::string endpoint;  // rtmp:// or rtmps:// URL, validated by the core
  std::string key;       // secret: never log it, never put it in a Reason
  // The configured destination (none for the single-destination commands) and
  // the canvas whose video it publishes.
  DestinationId destination{};
  CanvasId canvas = CanvasId::Horizontal;
};

class StreamEvents {
 public:
  virtual ~StreamEvents() = default;
  // The destination accepted the publish request and media is flowing. Also
  // reported again after a reconnection.
  virtual void live(SessionId session) = 0;
  // A live session lost its connection and the adapter is retrying by itself.
  // Not terminal: live, stopped, or failed follows.
  virtual void reconnecting(SessionId session, Reason reason) {
    (void)session;
    (void)reason;
  }
  // Reported after StreamingAdapter::stop completed the disconnect.
  virtual void stopped(SessionId session) = 0;
  // Rejection, interruption, or stall. The core redacts the key from the
  // message, but adapters should sanitize first.
  virtual void failed(SessionId session, Reason reason) = 0;
};

// Runs any number of sessions at once, one per destination. A session's failure
// never stops, restarts, or delays another.
class StreamingAdapter {
 public:
  virtual ~StreamingAdapter() = default;
  virtual void start(const StreamRequest& request, StreamEvents& events) = 0;
  // Valid while connecting or live. Reports stopped (or failed).
  virtual void stop(SessionId session) = 0;
};

// -------------------------------------------------------- media exchange ----

// Media callbacks are short and never block on UI work or the network.
class VideoSink {
 public:
  virtual ~VideoSink() = default;
  virtual void on_video_frame(SourceSlot slot, SessionId session,
                              const VideoFrame& frame) = 0;
};

// Blocks arrive raw; the media engine applies the slot's MicSettings
// (apply_mic_settings) and mixes the microphone with the system audio.
class AudioSink {
 public:
  virtual ~AudioSink() = default;
  virtual void on_audio_block(SourceSlot slot, SessionId session,
                              const AudioBlock& block) = 0;
};

enum class OutputKind : std::uint8_t { Recording, Streaming };

class PacketSink {
 public:
  virtual ~PacketSink() = default;
  // Must not block. A sink that falls behind drops or fails locally; it never
  // stalls the other output.
  virtual void on_packet(const EncodedPacket& packet) = 0;
};

// Implemented by the media engine. An output adapter attaches itself when its
// start() begins and detaches when it stops; the app bootstrap hands each
// adapter the distributor at construction. Attaching delivers the codec
// configuration packets first and then begins at a video keyframe. Detaching
// one output leaves the other's subscription active.
class PacketDistributor {
 public:
  virtual ~PacketDistributor() = default;
  virtual void attach(OutputKind output, PacketSink& sink) = 0;
  virtual void detach(OutputKind output) = 0;

  // Independent subscriptions, one per sink: any number of sinks may share a
  // canvas and its single video encoding, and the audio is shared by all. Same
  // delivery rules as attach (configuration first, then from a keyframe), with a
  // queue per sink. Subscribing a sink again replaces its subscription.
  // unsubscribe returns after the sink's last callback; do not call it from
  // on_packet. attach/detach(OutputKind) is the horizontal canvas.
  virtual void subscribe(CanvasId canvas, PacketSink& sink) = 0;
  virtual void unsubscribe(PacketSink& sink) = 0;
};

}  // namespace obsunix
