#include "obsunix/devices/device_adapter.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace obsunix::devices {
namespace {

// Runs release work off the caller's thread. A device that ends on its own is
// reported from the media thread, and destroying a stream from its own callback
// would deadlock, so that work is handed here.
class Reaper {
 public:
  Reaper() : thread_([this] { run(); }) {}
  ~Reaper() {
    {
      std::lock_guard lock(mu_);
      stop_ = true;
    }
    cv_.notify_one();
    thread_.join();
  }
  void post(std::function<void()> work) {
    {
      std::lock_guard lock(mu_);
      queue_.push_back(std::move(work));
    }
    cv_.notify_one();
  }

 private:
  void run() {
    std::unique_lock lock(mu_);
    for (;;) {
      cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
      if (queue_.empty()) return;
      auto work = std::move(queue_.front());
      queue_.pop_front();
      lock.unlock();
      work();
      lock.lock();
    }
  }

  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> queue_;
  bool stop_ = false;
  std::thread thread_;
};

// Peak meter shared by the sessions of one adapter. Written from the media
// thread, read from the UI thread.
class Meter {
 public:
  void feed(const AudioBlock& block) {
    float peak = 0.0f;
    for (const float s : block.interleaved()) peak = std::max(peak, std::fabs(s));
    float held = held_.load(std::memory_order_relaxed);
    while (peak > held && !held_.compare_exchange_weak(held, peak, std::memory_order_relaxed)) {
    }
  }
  void reset() { held_.store(0.0f, std::memory_order_relaxed); }
  // Returns the held peak on a -60..0 dB scale and lets it fall for the next
  // reading, so a short sound stays visible for a few redraws.
  float read() {
    const float held = held_.exchange(0.0f, std::memory_order_relaxed);
    const float shown = std::max(held, fallen_ * 0.85f);
    fallen_ = shown;
    if (shown <= 0.0f) return 0.0f;
    const float db = 20.0f * std::log10(shown);
    return std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
  }

 private:
  std::atomic<float> held_{0.0f};
  float fallen_ = 0.0f;  // UI thread only
};

// One open() request. It is the listener for the backend's stream, so every
// callback from the media thread meets here; what reaches the core or a sink
// goes through `mu_` after checking `closed_`, which is how "nothing after
// close()" holds even when a callback is already in flight.
class Session final : public DeviceListener, public std::enable_shared_from_this<Session> {
 public:
  Session(SourceSlot slot, SessionId id, std::string device_id, CaptureEvents& events,
          VideoSink* video, AudioSink* audio, Meter& meter, std::atomic<int>& live, Reaper& reaper)
      : slot_(slot), id_(id), device_id_(std::move(device_id)), events_(events), video_(video),
        audio_(audio), meter_(meter), live_(live), reaper_(reaper) {}

  void begin(DeviceBackend& backend) {
    auto stream = backend.open(device_id_, weak_from_this());
    std::unique_lock lock(mu_);
    // Closed or ended on its own before the stream was recorded: release it.
    if (closed_ || state_ == State::Done) {
      lock.unlock();
      stream.reset();
      return;
    }
    stream_ = std::move(stream);
  }

  // Core thread. Synchronous and idempotent: when it returns the stream is
  // stopped and no further event or block reaches the core or a sink.
  void close() {
    std::shared_ptr<DeviceStream> stream;
    {
      std::lock_guard lock(mu_);
      if (state_ == State::Open) live_.fetch_sub(1, std::memory_order_relaxed);
      closed_ = true;
      state_ = State::Done;
      stream = std::move(stream_);
    }
    stream.reset();
  }

  // --- DeviceListener (media thread) ---------------------------------------

  void opened(std::string label) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ != State::Opening) return;
    state_ = State::Open;
    live_.fetch_add(1, std::memory_order_relaxed);
    SourceDescriptor d;
    d.slot = slot_;
    d.device_id = device_id_;
    d.label = std::move(label);
    events_.opened(id_, std::move(d));
  }

  void video(const VideoFrame& frame) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ != State::Open || !video_) return;
    video_->on_video_frame(slot_, id_, frame);
  }

  void audio(const AudioBlock& block) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ != State::Open) return;
    meter_.feed(block);
    if (audio_) audio_->on_audio_block(id_, block);
  }

  void ended(Reason reason) override {
    std::shared_ptr<DeviceStream> stream;
    {
      std::lock_guard lock(mu_);
      if (closed_ || state_ == State::Done) return;
      const bool was_open = state_ == State::Open;
      if (was_open) live_.fetch_sub(1, std::memory_order_relaxed);
      state_ = State::Done;
      if (was_open) {
        reason.kind = ErrorKind::InputLost;
        events_.lost(id_, std::move(reason));
      } else {
        events_.failed(id_, std::move(reason));
      }
      stream = std::move(stream_);
    }
    // Released off this thread: the stream may be the caller.
    if (stream) reaper_.post([s = std::move(stream)]() mutable { s.reset(); });
  }

 private:
  enum class State { Opening, Open, Done };

  const SourceSlot slot_;
  const SessionId id_;
  const std::string device_id_;
  CaptureEvents& events_;
  VideoSink* video_;
  AudioSink* audio_;
  Meter& meter_;
  std::atomic<int>& live_;  // sessions of the adapter that are open right now
  Reaper& reaper_;

  std::mutex mu_;
  State state_ = State::Opening;
  bool closed_ = false;
  std::shared_ptr<DeviceStream> stream_;
};

class Adapter final : public DeviceAdapter {
 public:
  explicit Adapter(DeviceAdapterDeps deps) : deps_(std::move(deps)) {}

  ~Adapter() override {
    for (auto& [id, session] : sessions_) session->close();
    sessions_.clear();
  }

  std::vector<SourceDescriptor> list_sources(SourceSlot slot) override {
    std::vector<SourceDescriptor> out;
    if (slot != deps_.slot || !deps_.backend) return out;
    for (auto& info : deps_.backend->list()) {
      SourceDescriptor d;
      d.slot = slot;
      d.device_id = std::move(info.id);
      d.label = std::move(info.label);
      out.push_back(std::move(d));
    }
    return out;
  }

  void open(const OpenRequest& request, CaptureEvents& events) override {
    if (request.slot != deps_.slot) {
      events.failed(request.session,
                    {ErrorKind::Rejected, "This adapter does not serve that source"});
      return;
    }
    if (!deps_.backend) {
      events.failed(request.session,
                    {ErrorKind::Unavailable, "No device backend is available in this build"});
      return;
    }
    const std::string device = request.device_id.value_or(kDefaultDevice);
    auto session = std::make_shared<Session>(deps_.slot, request.session, device, events,
                                             deps_.video, deps_.audio, meter_, live_, reaper_);
    sessions_[request.session.value] = session;
    if (deps_.slot == SourceSlot::Microphone) meter_.reset();
    session->begin(*deps_.backend);
  }

  void close(SessionId session) override {
    const auto it = sessions_.find(session.value);
    if (it == sessions_.end()) return;
    it->second->close();
    sessions_.erase(it);
  }

  std::optional<float> level() override {
    if (deps_.slot != SourceSlot::Microphone || live_.load(std::memory_order_relaxed) <= 0) {
      return std::nullopt;
    }
    return meter_.read();
  }

 private:
  DeviceAdapterDeps deps_;
  Meter meter_;
  Reaper reaper_;  // after meter_: destroyed first, so no work outlives its users
  std::atomic<int> live_{0};
  std::map<std::uint64_t, std::shared_ptr<Session>> sessions_;  // core thread only
};

}  // namespace

std::unique_ptr<DeviceAdapter> make_device_adapter(DeviceAdapterDeps deps) {
  return std::make_unique<Adapter>(std::move(deps));
}

}  // namespace obsunix::devices
