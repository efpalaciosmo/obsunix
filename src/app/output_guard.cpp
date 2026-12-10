#include "output_guard.hpp"

namespace obsunix::app {

// ---------------------------------------------------------------- recording

void GuardedRecording::start(const RecordingRequest& request, RecordingEvents& events) {
  if (const auto encoder = check_(); !encoder) {
    events.failed(request.session, encoder.error(), std::nullopt);
    return;
  }
  {
    std::lock_guard lock(mu_);
    events_ = &events;
    active_ = request.session;
  }
  inner_.start(request, *this);
}

void GuardedRecording::stop(SessionId session) { inner_.stop(session); }

void GuardedRecording::fault(const Reason& reason) {
  SessionId session;
  {
    std::lock_guard lock(mu_);
    if (!active_) return;
    session = std::exchange(active_, {});
    events_->failed(session, reason, std::nullopt);
  }
  inner_.stop(session);  // release the file; whatever it reports now is ignored
}

void GuardedRecording::started(SessionId session) {
  std::lock_guard lock(mu_);
  if (session == active_) events_->started(session);
}

void GuardedRecording::saved(SessionId session, std::filesystem::path path) {
  std::lock_guard lock(mu_);
  if (session != active_) return;
  active_ = {};
  events_->saved(session, std::move(path));
}

void GuardedRecording::failed(SessionId session, Reason reason,
                              std::optional<std::filesystem::path> partial_path) {
  std::lock_guard lock(mu_);
  if (session != active_) return;
  active_ = {};
  events_->failed(session, std::move(reason), std::move(partial_path));
}

// ---------------------------------------------------------------- streaming

void GuardedStreaming::start(const StreamRequest& request, StreamEvents& events) {
  if (const auto encoder = check_(); !encoder) {
    events.failed(request.session, encoder.error());
    return;
  }
  {
    std::lock_guard lock(mu_);
    events_ = &events;
    active_[request.session] = request.canvas;
  }
  inner_.start(request, *this);
}

void GuardedStreaming::stop(SessionId session) { inner_.stop(session); }

void GuardedStreaming::fault(const Reason& reason, std::optional<CanvasId> canvas) {
  std::vector<SessionId> sessions;
  {
    std::lock_guard lock(mu_);
    std::erase_if(active_, [&](const auto& entry) {
      if (canvas && entry.second != *canvas) return false;
      sessions.push_back(entry.first);
      return true;
    });
    for (const auto session : sessions) events_->failed(session, reason);
  }
  for (const auto session : sessions) inner_.stop(session);
}

void GuardedStreaming::live(SessionId session) {
  std::lock_guard lock(mu_);
  if (active_.contains(session)) events_->live(session);
}

void GuardedStreaming::reconnecting(SessionId session, Reason reason) {
  std::lock_guard lock(mu_);
  if (active_.contains(session)) events_->reconnecting(session, std::move(reason));
}

void GuardedStreaming::stopped(SessionId session) {
  std::lock_guard lock(mu_);
  if (active_.erase(session)) events_->stopped(session);
}

void GuardedStreaming::failed(SessionId session, Reason reason) {
  std::lock_guard lock(mu_);
  if (active_.erase(session)) events_->failed(session, std::move(reason));
}

}  // namespace obsunix::app
