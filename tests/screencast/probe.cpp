// Manual host check for P1: runs the real desktop path (portal picker, then
// PipeWire frames) and prints what happened. Not a registered test, because it
// shows the desktop's share picker and needs a person to choose a source.
//
//   build/tests/screencast/obsunix-screencast-probe [seconds-to-capture]
//
// Exit status: 0 frames received, 1 failed or no frames, 2 cancelled.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "obsunix/screencast/screencast.hpp"

using namespace obsunix;

namespace {

class Probe final : public CaptureEvents, public VideoSink {
 public:
  void opened(SessionId, SourceDescriptor d) override {
    std::printf("opened: %s (kind=%s, node=%s)\n", d.label.c_str(), std::string(to_string(d.share_kind)).c_str(),
                d.stream.pipewire_node_id ? std::to_string(*d.stream.pipewire_node_id).c_str() : "-");
    finish(State::Open);
  }
  void cancelled(SessionId) override { std::puts("cancelled by the user"); finish(State::Cancelled); }
  void failed(SessionId, Reason r) override {
    std::printf("failed: %s (%s)\n", r.message.c_str(), std::string(to_string(r.kind)).c_str());
    finish(State::Failed);
  }
  void lost(SessionId, Reason r) override {
    std::printf("lost: %s (%s)\n", r.message.c_str(), std::string(to_string(r.kind)).c_str());
    lost_ = true;
  }
  void on_video_frame(SourceSlot, SessionId, const VideoFrame& f) override {
    if (frames_++ == 0) {
      std::printf("first frame: %ux%u, format=%d, stride=%u, pts=%lld ns\n", f.width, f.height,
                  static_cast<int>(f.format), f.planes[0].stride, static_cast<long long>(f.pts.count()));
    }
  }

  enum class State { Waiting, Open, Cancelled, Failed };
  State wait(std::chrono::seconds timeout) {
    std::unique_lock lock(mu_);
    cv_.wait_for(lock, timeout, [&] { return state_ != State::Waiting; });
    return state_;
  }
  int frames() const { return frames_; }
  bool was_lost() const { return lost_; }

 private:
  void finish(State s) { { std::lock_guard l(mu_); state_ = s; } cv_.notify_all(); }
  std::mutex mu_;
  std::condition_variable cv_;
  State state_ = State::Waiting;
  std::atomic<int> frames_{0};
  std::atomic<bool> lost_{false};
};

}  // namespace

int main(int argc, char** argv) {
  const int seconds = argc > 1 ? std::atoi(argv[1]) : 3;
  const auto support = screencast::backend_support();
  std::printf("built with portal=%d pipewire=%d\n", support.portal, support.pipewire);

  SteadyClock clock;
  Probe probe;
  auto adapter = screencast::make_desktop_screencast_adapter(&probe, clock);
  std::puts("opening: choose a monitor or window in the desktop picker (120 s)");
  adapter->open(OpenRequest{SourceSlot::Screen, SessionId{1}, std::nullopt}, probe);

  switch (probe.wait(std::chrono::seconds(120))) {
    case Probe::State::Cancelled: return 2;
    case Probe::State::Failed:
    case Probe::State::Waiting: return 1;
    case Probe::State::Open: break;
  }
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  std::printf("frames in %d s: %d%s\n", seconds, probe.frames(), probe.was_lost() ? " (share was lost)" : "");
  adapter->close(SessionId{1});
  std::puts("closed");
  return probe.frames() > 0 ? 0 : 1;
}
