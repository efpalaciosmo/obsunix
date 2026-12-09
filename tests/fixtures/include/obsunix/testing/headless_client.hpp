#pragma once

// A minimal consumer that needs no compositor, capture session, or toolkit:
// it subscribes to core state, issues commands, and records what it observes.
// Use it as the reference for how a second UI or a test harness talks to the
// core.

#include <optional>
#include <string>
#include <vector>

#include "obsunix/core.hpp"
#include "obsunix/format.hpp"

namespace obsunix::testing {

class HeadlessClient final : public StateObserver {
 public:
  explicit HeadlessClient(Core& core) : core_(core) { subscription_ = core_.subscribe(*this); }
  ~HeadlessClient() override { core_.unsubscribe(subscription_); }
  HeadlessClient(const HeadlessClient&) = delete;
  HeadlessClient& operator=(const HeadlessClient&) = delete;

  // Submits a command and pumps the core until its queue is empty.
  CommandId issue(Command command) {
    const auto id = core_.submit(std::move(command));
    core_.pump();
    return id;
  }
  // Pumps without issuing anything (after completing a fake adapter request).
  void pump() { core_.pump(); }

  // The snapshot delivered when subscribing.
  const Snapshot& initial() const { return initial_; }
  // State rebuilt purely from the initial snapshot and the updates received.
  const Snapshot& state() const { return mirror_; }
  // True if the rebuilt state equals the core's own snapshot.
  bool mirrors_core() const { return mirror_ == core_.snapshot(); }

  const std::vector<Update>& updates() const { return updates_; }
  void clear_updates() { updates_.clear(); }

  // One line per update since the last clear, formatted by to_text().
  std::vector<std::string> transcript() const {
    std::vector<std::string> lines;
    for (const auto& u : updates_) lines.push_back(to_text(u));
    return lines;
  }

  // The reason a command was rejected, if it was.
  std::optional<Reason> rejection(CommandId command) const {
    for (const auto& u : updates_) {
      if (u.cause == command) {
        if (const auto* r = std::get_if<CommandRejected>(&u.event)) return r->reason;
      }
    }
    return std::nullopt;
  }

  void on_snapshot(const Snapshot& snapshot) override {
    initial_ = snapshot;
    mirror_ = snapshot;
  }
  void on_update(const Update& update) override {
    updates_.push_back(update);
    apply_update(mirror_, update);
  }

 private:
  Core& core_;
  SubscriptionId subscription_;
  Snapshot initial_;
  Snapshot mirror_;
  std::vector<Update> updates_;
};

}  // namespace obsunix::testing
