#pragma once

// Records what the streaming adapter reports, for any number of sessions.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "obsunix/adapters.hpp"

namespace obsunix::streaming::testing {

struct EventLog final : StreamEvents {
  struct Event {
    SessionId session;
    std::string state;
    std::optional<Reason> reason;
  };
  std::mutex mu;
  std::condition_variable cv;
  std::vector<Event> events;

  void live(SessionId id) override { push({id, "live", {}}); }
  void reconnecting(SessionId id, Reason reason) override { push({id, "reconnecting", std::move(reason)}); }
  void stopped(SessionId id) override { push({id, "stopped", {}}); }
  void failed(SessionId id, Reason reason) override { push({id, "failed", std::move(reason)}); }

  void push(Event e) {
    {
      std::lock_guard lock(mu);
      events.push_back(std::move(e));
    }
    cv.notify_all();
  }

  bool wait(std::size_t count, std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, timeout, [&] { return events.size() >= count; });
  }

  // Waits until `session` reported `state` at least `count` times.
  bool wait_state(SessionId session, const std::string& state, std::size_t count = 1,
                  std::chrono::milliseconds timeout = std::chrono::seconds(8)) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, timeout, [&] {
      return static_cast<std::size_t>(std::ranges::count_if(events, [&](const Event& e) {
               return e.session == session && e.state == state;
             })) >= count;
    });
  }

  std::vector<Event> snapshot() {
    std::lock_guard lock(mu);
    return events;
  }

  // The states one session reported, with consecutive repeats collapsed.
  std::vector<std::string> states(SessionId session) {
    std::vector<std::string> out;
    for (const auto& e : snapshot()) {
      if (e.session == session && (out.empty() || out.back() != e.state)) out.push_back(e.state);
    }
    return out;
  }
};

}  // namespace obsunix::streaming::testing
