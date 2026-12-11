#include "obsunix/screencast/screencast_adapter.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace obsunix::screencast {
namespace {

// Runs release work off the caller's thread. A session that ends on its own
// (share revoked, stream broken) is released from the portal or media thread
// that reported it; destroying a receiver from its own callback would
// deadlock, so that work is handed here.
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
      if (queue_.empty()) return;  // stop_ and drained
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

std::string label_for(const PortalStream& stream, const StreamFormat* format) {
  std::string label = stream.kind == ShareKind::Window ? "Shared window" : "Shared display";
  std::uint32_t w = 0, h = 0;
  if (format && format->width) {
    w = format->width;
    h = format->height;
  } else if (stream.size) {
    w = static_cast<std::uint32_t>(stream.size->first);
    h = static_cast<std::uint32_t>(stream.size->second);
  }
  if (w && h) label += " (" + std::to_string(w) + "x" + std::to_string(h) + ")";
  return label;
}

class Adapter;

// One open() request: the portal flow and, once granted, the PipeWire stream.
// It is the listener for both, so callbacks from the portal thread and the
// media thread meet here. Everything that reaches the core or the sink goes
// through `mu_` after checking `closed_`, which is how "nothing after close()"
// holds even when a callback is already in flight on another thread.
class Session final : public PortalListener,
                      public StreamListener,
                      public std::enable_shared_from_this<Session> {
 public:
  Session(SessionId id, CaptureEvents& events, VideoSink* sink, PortalClient& portal,
          StreamReceiverFactory& receivers, Reaper& reaper)
      : id_(id), events_(events), sink_(sink), portal_(portal), receivers_(receivers),
        reaper_(reaper) {}

  void begin(const PortalRequest& request) {
    // The handle is stored under the lock, after the portal returned, so that
    // a callback running concurrently on the portal thread sees a consistent
    // state: it either sees no handle yet or the final one.
    const auto handle = portal_.begin(request, shared_from_this());
    std::unique_lock lock(mu_);
    handle_ = handle;
    // Closed, or ended on its own before the handle was recorded: the portal
    // session still needs releasing.
    const bool release = closed_ || state_ == State::Done;
    lock.unlock();
    if (release) portal_.close(handle);
  }

  // Core thread. Synchronous and idempotent: when it returns the portal
  // session is closed, the stream is disconnected, and no further event or
  // frame reaches the core or the sink.
  void close() {
    PortalHandle handle;
    std::shared_ptr<StreamReceiver> receiver;
    {
      std::lock_guard lock(mu_);
      closed_ = true;
      state_ = State::Done;
      handle = std::exchange(handle_, {});
      receiver = std::move(receiver_);
    }
    if (handle) portal_.close(handle);
    receiver.reset();  // disconnects; the portal fd goes with it
  }

  // --- PortalListener (portal thread) --------------------------------------

  void granted(PortalGrant grant) override {
    std::shared_ptr<StreamReceiver> receiver;
    PortalStream stream;
    {
      std::lock_guard lock(mu_);
      if (closed_ || state_ != State::Portal) return;  // fd closes with `grant`
      if (grant.streams.empty() || !grant.pipewire_fd) {
        finish_locked(Terminal::Failed,
                      {ErrorKind::Unavailable, "The desktop did not provide a screen stream"});
        return;
      }
      // One screen slot: take the first stream (SelectSources asks for one).
      stream = grant.streams.front();
      stream_ = stream;
      state_ = State::Connecting;
      receiver_ = receivers_.create();
      receiver = receiver_;
    }
    // Outside the lock: connect() may call back synchronously.
    receiver->connect(std::move(grant.pipewire_fd), stream.node_id, weak_from_this());
  }

  void cancelled() override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ != State::Portal) return;
    finish_locked(Terminal::Cancelled, {ErrorKind::Cancelled, "Screen sharing was cancelled"});
  }

  void failed(Reason reason) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ == State::Done) return;
    finish_locked(Terminal::Failed, std::move(reason));
  }

  void closed(Reason reason) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ == State::Done) return;
    if (reason.kind == ErrorKind::Internal) reason.kind = ErrorKind::InputLost;
    finish_locked(state_ == State::Open ? Terminal::Lost : Terminal::Failed, std::move(reason));
  }

  // --- StreamListener (media thread) ---------------------------------------

  void connected(const StreamFormat& format) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ != State::Connecting) return;
    state_ = State::Open;
    SourceDescriptor d;
    d.slot = SourceSlot::Screen;
    d.device_id = "portal-stream:" + std::to_string(stream_.node_id);
    d.label = label_for(stream_, &format);
    d.share_kind = stream_.kind;
    d.stream.pipewire_node_id = stream_.node_id;
    // The object serial is not part of the portal response; leave it unset
    // rather than reuse the node id, which has a different role.
    events_.opened(id_, std::move(d));
  }

  void frame(const VideoFrame& frame) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ != State::Open || !sink_) return;
    sink_->on_video_frame(SourceSlot::Screen, id_, frame);
  }

  void ended(Reason reason) override {
    std::lock_guard lock(mu_);
    if (closed_ || state_ == State::Done || state_ == State::Portal) return;
    if (state_ == State::Open) {
      reason.kind = ErrorKind::InputLost;
      finish_locked(Terminal::Lost, std::move(reason));
    } else {
      finish_locked(Terminal::Failed, std::move(reason));
    }
  }

 private:
  enum class State { Portal, Connecting, Open, Done };
  enum class Terminal { Cancelled, Failed, Lost };

  // Reports the single terminal event and hands resource release to the
  // reaper (the caller is a portal or media thread).
  void finish_locked(Terminal how, Reason reason) {
    state_ = State::Done;
    switch (how) {
      case Terminal::Cancelled: events_.cancelled(id_); break;
      case Terminal::Failed: events_.failed(id_, std::move(reason)); break;
      case Terminal::Lost: events_.lost(id_, std::move(reason)); break;
    }
    reaper_.post([self = shared_from_this(), handle = std::exchange(handle_, {}),
                  receiver = std::move(receiver_)]() mutable {
      if (handle) self->portal_.close(handle);
      receiver.reset();
    });
  }

  const SessionId id_;
  CaptureEvents& events_;
  VideoSink* const sink_;
  PortalClient& portal_;
  StreamReceiverFactory& receivers_;
  Reaper& reaper_;

  std::mutex mu_;
  bool closed_ = false;
  State state_ = State::Portal;
  PortalHandle handle_;
  PortalStream stream_;
  std::shared_ptr<StreamReceiver> receiver_;
};

class Adapter final : public CaptureAdapter {
 public:
  explicit Adapter(ScreenCastDeps deps) : deps_(std::move(deps)) {}

  ~Adapter() override {
    std::map<SessionId, std::shared_ptr<Session>> sessions;
    {
      std::lock_guard lock(mu_);
      sessions.swap(sessions_);
    }
    for (auto& [id, session] : sessions) session->close();
  }

  std::vector<SourceDescriptor> list_sources(SourceSlot) override {
    return {};  // the desktop picker chooses; nothing to enumerate
  }

  void open(const OpenRequest& request, CaptureEvents& events) override {
    if (request.slot != SourceSlot::Screen) {
      events.failed(request.session,
                    {ErrorKind::Unavailable, "The screen adapter only handles the screen slot"});
      return;
    }
    if (!deps_.portal || !deps_.receivers) {
      events.failed(request.session,
                    {ErrorKind::Unavailable, "Screen capture is not available in this build"});
      return;
    }
    auto session = std::make_shared<Session>(request.session, events, deps_.sink, *deps_.portal,
                                             *deps_.receivers, reaper_);
    {
      std::lock_guard lock(mu_);
      sessions_[request.session] = session;
    }
    PortalRequest portal_request = deps_.request;
    if (deps_.parent_window) portal_request.parent_window = deps_.parent_window();
    session->begin(portal_request);
  }

  void close(SessionId id) override {
    std::shared_ptr<Session> session;
    {
      std::lock_guard lock(mu_);
      auto it = sessions_.find(id);
      if (it == sessions_.end()) return;
      session = std::move(it->second);
      sessions_.erase(it);
    }
    session->close();
  }

 private:
  ScreenCastDeps deps_;
  std::mutex mu_;
  std::map<SessionId, std::shared_ptr<Session>> sessions_;
  // Declared last so it is destroyed first: queued releases still reference
  // the sessions and the portal, which outlive it.
  Reaper reaper_;
};

}  // namespace

std::unique_ptr<CaptureAdapter> make_screencast_adapter(ScreenCastDeps deps) {
  return std::make_unique<Adapter>(std::move(deps));
}

}  // namespace obsunix::screencast
