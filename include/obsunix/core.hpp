#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/commands.hpp"
#include "obsunix/ids.hpp"
#include "obsunix/media.hpp"
#include "obsunix/state.hpp"

namespace obsunix {

// Receives the consistent initial snapshot, then every update after it, in
// order, on the core thread. Callbacks may call Core::submit; they must not
// call pump().
class StateObserver {
 public:
  virtual ~StateObserver() = default;
  virtual void on_snapshot(const Snapshot& snapshot) = 0;
  virtual void on_update(const Update& update) = 0;
};

struct CoreAdapters {
  CaptureAdapter& screen;
  CaptureAdapter& camera;
  CaptureAdapter& microphone;
  RecordingAdapter& recording;
  StreamingAdapter& streaming;
  // Optional: without it, selecting system audio fails as unavailable.
  CaptureAdapter* system_audio = nullptr;
};

// Scene state, source and output coordination, commands, and event delivery.
// Independent of any UI toolkit, capture backend, or media library.
//
// Threading model (deterministic by construction):
//   * submit() and every call on the *Events interfaces are thread-safe and
//     only enqueue.
//   * Everything else (pump, subscribe, unsubscribe, snapshot, shutdown, and all
//     adapter and observer callbacks) runs on one "core thread": whichever
//     thread calls pump(). A UI sets a wake handler and pumps from its loop; a
//     test pumps explicitly.
//   * pump() processes the queue in FIFO order until it is empty, including work
//     enqueued while it runs. The same inputs in the same order therefore
//     produce the same updates. The core reads no wall clock; timestamps in
//     state come from the injected Clock.
class Core {
 public:
  // `scenes` restores saved scenes. Entries without a positive unique id or a
  // name, or with invalid layers, are skipped; if none is usable the core starts
  // with one default scene. `active` falls back to the first.
  Core(CoreAdapters adapters, Clock& clock, std::vector<Scene> scenes = {},
       SceneId active = {});
  ~Core();
  Core(const Core&) = delete;
  Core& operator=(const Core&) = delete;

  // Enqueues a command and returns its id. The outcome arrives as updates whose
  // `cause` is this id (state change, or CommandRejected).
  CommandId submit(Command command);

  // Called (from the posting thread, outside the core's lock) whenever work is
  // enqueued, so an event loop can schedule pump(). Optional.
  void set_wake_handler(std::function<void()> handler);

  // Processes queued commands and adapter events. Returns the number of items
  // processed. Re-entrant calls return 0.
  std::size_t pump();

  // Delivers the current snapshot to `observer` immediately, then every
  // subsequent update. The observer must outlive its subscription.
  SubscriptionId subscribe(StateObserver& observer);
  void unsubscribe(SubscriptionId subscription);

  Snapshot snapshot() const;

  // The stored key of a destination, empty if it has none. Only for the host's
  // secret store (core thread): never log it, show it, or put it in a Reason.
  std::string stream_key(DestinationId destination) const;

  // Event sinks to hand to adapters (they already receive them in open/start).
  CaptureEvents& capture_events();
  RecordingEvents& recording_events();
  StreamEvents& stream_events();

  // Releases every capture source and cancels pending opens (adapter close()),
  // leaving the slots Disabled. Idempotent. Does not touch outputs: stop them
  // first and wait for Snapshot::outputs_idle(), then call this. Adapters must
  // be quiet before the Core is destroyed.
  void shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix
