#pragma once

// Stand-ins for backends that are not built or not integrated yet. Every
// request ends with an Unavailable failure that says why, so the core and any
// client see a complete, honest lifecycle.

#include <string>

#include "obsunix/obsunix.hpp"

namespace obsunix::app {

class UnavailableCapture final : public CaptureAdapter {
 public:
  explicit UnavailableCapture(std::string why = "No capture backend is available in this build")
      : why_(std::move(why)) {}
  std::vector<SourceDescriptor> list_sources(SourceSlot) override { return {}; }
  void open(const OpenRequest& request, CaptureEvents& events) override {
    events.failed(request.session, Reason{ErrorKind::Unavailable, why_});
  }
  void close(SessionId) override {}

 private:
  std::string why_;
};

class UnavailableRecording final : public RecordingAdapter {
 public:
  explicit UnavailableRecording(
      std::string why = "No recording backend is available in this build")
      : why_(std::move(why)) {}
  void start(const RecordingRequest& request, RecordingEvents& events) override {
    events.failed(request.session, Reason{ErrorKind::Unavailable, why_}, std::nullopt);
  }
  void stop(SessionId) override {}

 private:
  std::string why_;
};

class UnavailableStreaming final : public StreamingAdapter {
 public:
  explicit UnavailableStreaming(
      std::string why = "No streaming backend is available in this build")
      : why_(std::move(why)) {}
  void start(const StreamRequest& request, StreamEvents& events) override {
    events.failed(request.session, Reason{ErrorKind::Unavailable, why_});
  }
  void stop(SessionId) override {}

 private:
  std::string why_;
};

}  // namespace obsunix::app
