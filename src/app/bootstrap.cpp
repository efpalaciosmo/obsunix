#include "bootstrap.hpp"

#include <cstring>
#include <iostream>

#ifndef OBSUNIX_VERSION
#define OBSUNIX_VERSION "unknown"
#endif

namespace obsunix::app {
namespace {

constexpr const char* kNoCapture = "No capture backend is available in this build";

class TextObserver final : public StateObserver {
 public:
  explicit TextObserver(std::ostream& out) : out_(out) {}
  void on_snapshot(const Snapshot& s) override { out_ << to_text(s); }
  void on_update(const Update& u) override { out_ << to_text(u) << '\n'; }

 private:
  std::ostream& out_;
};

void print_usage(std::ostream& out) {
  out << "usage: obsunix [--self-check | --version | --help]\n";
}

}  // namespace

void UnavailableCapture::open(const OpenRequest& request, CaptureEvents& events) {
  events.failed(request.session, Reason{ErrorKind::Unavailable, kNoCapture});
}

void UnavailableRecording::start(const RecordingRequest& request, RecordingEvents& events) {
  events.failed(request.session,
                Reason{ErrorKind::Unavailable, "No recording backend is available in this build"},
                std::nullopt);
}

void UnavailableStreaming::start(const StreamRequest& request, StreamEvents& events) {
  events.failed(request.session,
                Reason{ErrorKind::Unavailable, "No streaming backend is available in this build"});
}

int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err) {
  bool self_check = false;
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
      self_check = true;
    } else {
      err << "obsunix: unknown option '" << argv[i] << "'\n";
      print_usage(err);
      return 2;
    }
  }

  SteadyClock clock;
  UnavailableCapture capture;
  UnavailableRecording recording;
  UnavailableStreaming streaming;
  Core core({capture, capture, capture, recording, streaming}, clock);

  TextObserver printer(out);
  const auto subscription = core.subscribe(printer);

  int status = 0;
  if (self_check) {
    // A request to a stubbed backend must end in a visible, explained failure.
    core.submit(SelectSource{SourceSlot::Screen, std::nullopt});
    core.pump();
    const auto source = core.snapshot().source(SourceSlot::Screen);
    if (source.status != SourceStatus::Failed || !source.reason ||
        source.reason->kind != ErrorKind::Unavailable) {
      err << "self-check failed: screen source did not report Unavailable\n";
      status = 1;
    } else {
      out << "self-check ok\n";
    }
  } else {
    out << "No studio UI or capture backend is linked into this build.\n";
  }

  core.unsubscribe(subscription);
  core.shutdown();
  return status;
}

}  // namespace obsunix::app
