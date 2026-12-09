#pragma once

#include <iosfwd>

#include "obsunix/obsunix.hpp"

namespace obsunix::app {

// Stand-ins used until a concrete backend is registered. Every request ends
// with an Unavailable failure that says why, so the core and any client see a
// complete, honest lifecycle even in a build with no capture or output modules.
class UnavailableCapture final : public CaptureAdapter {
 public:
  std::vector<SourceDescriptor> list_sources(SourceSlot) override { return {}; }
  void open(const OpenRequest& request, CaptureEvents& events) override;
  void close(SessionId) override {}
};

class UnavailableRecording final : public RecordingAdapter {
 public:
  void start(const RecordingRequest& request, RecordingEvents& events) override;
  void stop(SessionId) override {}
};

class UnavailableStreaming final : public StreamingAdapter {
 public:
  void start(const StreamRequest& request, StreamEvents& events) override;
  void stop(SessionId) override {}
};

// Process entry point, separated from main() so it can be tested.
//   (no args)      print the initial core snapshot
//   --self-check   exercise the core against the stubs; exit 0 on success
//   --version      print version and contract revision
int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err);

}  // namespace obsunix::app
