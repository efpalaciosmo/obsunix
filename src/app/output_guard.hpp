#pragma once

// Decorators for the recording and streaming adapters (P4/P5). They add the two
// rules that belong to the integration rather than to either output:
//
//   * Before an output starts, the media engine must be able to encode. If it
//     cannot (no H.264 or AAC encoder installed), the start fails at once with
//     the engine's reason instead of an output that connects and receives
//     nothing.
//   * If the encoder fails while an output is active, that output fails locally
//     with the reason, its adapter is told to stop (so it closes its file or
//     connection), and anything the adapter reports afterwards for that session
//     is ignored.
//
// Both outputs are guarded independently; a fault fails each active one.

#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <map>
#include <vector>
#include <string>
#include <utility>

#include "obsunix/adapters.hpp"

namespace obsunix::app {

// Returns the encoder description, or why encoding cannot run.
using EncoderCheck = std::function<std::expected<std::string, Reason>()>;

class GuardedRecording final : public RecordingAdapter, private RecordingEvents {
 public:
  GuardedRecording(RecordingAdapter& inner, EncoderCheck check)
      : inner_(inner), check_(std::move(check)) {}

  void start(const RecordingRequest& request, RecordingEvents& events) override;
  void stop(SessionId session) override;

  // Called when the encoder failed. Thread-safe.
  void fault(const Reason& reason);

 private:
  void started(SessionId session) override;
  void saved(SessionId session, std::filesystem::path path) override;
  void failed(SessionId session, Reason reason,
              std::optional<std::filesystem::path> partial_path) override;

  RecordingAdapter& inner_;
  EncoderCheck check_;
  std::mutex mu_;
  RecordingEvents* events_ = nullptr;
  SessionId active_;  // reported to the core and not finished yet
};

class GuardedStreaming final : public StreamingAdapter, private StreamEvents {
 public:
  GuardedStreaming(StreamingAdapter& inner, EncoderCheck check)
      : inner_(inner), check_(std::move(check)) {}

  void start(const StreamRequest& request, StreamEvents& events) override;
  void stop(SessionId session) override;

  // Fails the sessions of `canvas`, or every session without one.
  void fault(const Reason& reason, std::optional<CanvasId> canvas = std::nullopt);

 private:
  void live(SessionId session) override;
  void reconnecting(SessionId session, Reason reason) override;
  void stopped(SessionId session) override;
  void failed(SessionId session, Reason reason) override;

  StreamingAdapter& inner_;
  EncoderCheck check_;
  std::mutex mu_;
  StreamEvents* events_ = nullptr;
  std::map<SessionId, CanvasId> active_;  // one per streaming destination
};

}  // namespace obsunix::app
