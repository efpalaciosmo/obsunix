#include "obsunix/core.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <utility>
#include <variant>
#include <vector>

namespace obsunix {
namespace {

template <class... Ts>
struct Overloaded : Ts... {
  using Ts::operator()...;
};

// Everything the core processes arrives through one FIFO inbox.
struct CommandItem { CommandId id; Command command; };
struct CaptureOpened { SessionId session; SourceDescriptor descriptor; };
struct CaptureCancelled { SessionId session; };
struct CaptureFailed { SessionId session; Reason reason; };
struct CaptureLost { SessionId session; Reason reason; };
struct RecordingStarted { SessionId session; };
struct RecordingSaved { SessionId session; std::filesystem::path path; };
struct RecordingFailed {
  SessionId session;
  Reason reason;
  std::optional<std::filesystem::path> partial_path;
};
struct StreamLive { SessionId session; };
struct StreamStopped { SessionId session; };
struct StreamFailed { SessionId session; Reason reason; };

using Item = std::variant<CommandItem, CaptureOpened, CaptureCancelled,
                          CaptureFailed, CaptureLost, RecordingStarted,
                          RecordingSaved, RecordingFailed, StreamLive,
                          StreamStopped, StreamFailed>;

bool recording_busy(RecordingPhase p) {
  return p == RecordingPhase::Starting || p == RecordingPhase::Recording ||
         p == RecordingPhase::Finalizing;
}

bool stream_busy(StreamPhase p) {
  return p == StreamPhase::Connecting || p == StreamPhase::Live ||
         p == StreamPhase::Stopping;
}

bool has_rtmp_scheme(const std::string& endpoint) {
  auto starts_with = [&](std::string_view prefix) {
    return endpoint.size() > prefix.size() &&
           std::equal(prefix.begin(), prefix.end(), endpoint.begin(),
                      [](char a, char b) {
                        return a == (b >= 'A' && b <= 'Z' ? b - 'A' + 'a' : b);
                      });
  };
  return starts_with("rtmp://") || starts_with("rtmps://");
}

constexpr const char* kKeyMask = "********";

}  // namespace

struct Core::Impl {
  // Adapters hold these as CaptureEvents&, RecordingEvents&, StreamEvents&.
  // They are separate objects because the three interfaces share method names
  // and signatures (CaptureEvents::failed and StreamEvents::failed).
  struct CaptureSink final : CaptureEvents {
    explicit CaptureSink(Impl& i) : impl(i) {}
    void opened(SessionId s, SourceDescriptor d) override { impl.post(CaptureOpened{s, std::move(d)}); }
    void cancelled(SessionId s) override { impl.post(CaptureCancelled{s}); }
    void failed(SessionId s, Reason r) override { impl.post(CaptureFailed{s, std::move(r)}); }
    void lost(SessionId s, Reason r) override { impl.post(CaptureLost{s, std::move(r)}); }
    Impl& impl;
  };
  struct RecordingSink final : RecordingEvents {
    explicit RecordingSink(Impl& i) : impl(i) {}
    void started(SessionId s) override { impl.post(RecordingStarted{s}); }
    void saved(SessionId s, std::filesystem::path p) override { impl.post(RecordingSaved{s, std::move(p)}); }
    void failed(SessionId s, Reason r, std::optional<std::filesystem::path> partial) override {
      impl.post(RecordingFailed{s, std::move(r), std::move(partial)});
    }
    Impl& impl;
  };
  struct StreamSink final : StreamEvents {
    explicit StreamSink(Impl& i) : impl(i) {}
    void live(SessionId s) override { impl.post(StreamLive{s}); }
    void stopped(SessionId s) override { impl.post(StreamStopped{s}); }
    void failed(SessionId s, Reason r) override { impl.post(StreamFailed{s, std::move(r)}); }
    Impl& impl;
  };

  Impl(CoreAdapters a, Clock& c)
      : adapters(a), clock(c), capture_sink(*this), recording_sink(*this), stream_sink(*this) {}

  // ---- thread-safe inbox -------------------------------------------------

  void post(Item item) {
    std::function<void()> wake_copy;
    {
      std::lock_guard lock(inbox_mutex);
      inbox.push_back(std::move(item));
      wake_copy = wake;
    }
    if (wake_copy) wake_copy();
  }

  CommandId submit(Command command) {
    CommandId id;
    std::function<void()> wake_copy;
    {
      std::lock_guard lock(inbox_mutex);
      id = CommandId{++last_command};
      inbox.push_back(CommandItem{id, std::move(command)});
      wake_copy = wake;
    }
    if (wake_copy) wake_copy();
    return id;
  }

  // ---- core-thread state -------------------------------------------------

  CoreAdapters adapters;
  Clock& clock;
  CaptureSink capture_sink;
  RecordingSink recording_sink;
  StreamSink stream_sink;

  std::mutex inbox_mutex;
  std::deque<Item> inbox;
  std::function<void()> wake;
  std::uint64_t last_command = 0;

  Snapshot state;
  std::uint64_t last_session = 0;
  std::string stream_key;  // secret: never copied into state, updates, or messages
  bool pumping = false;

  struct Subscriber { SubscriptionId id; StateObserver* observer; };
  std::vector<Subscriber> subscribers;
  std::uint64_t last_subscription = 0;

  SessionId new_session() { return SessionId{++last_session}; }

  CaptureAdapter& capture(SourceSlot slot) {
    switch (slot) {
      case SourceSlot::Screen: return adapters.screen;
      case SourceSlot::Camera: return adapters.camera;
      case SourceSlot::Microphone: return adapters.microphone;
    }
    return adapters.screen;
  }

  // ---- publishing --------------------------------------------------------

  bool still_subscribed(SubscriptionId id) const {
    return std::any_of(subscribers.begin(), subscribers.end(),
                       [&](const Subscriber& s) { return s.id == id; });
  }

  void emit(Event event, std::optional<CommandId> cause) {
    Update update{++state.sequence, cause, std::move(event)};
    const auto targets = subscribers;  // observers may unsubscribe while we deliver
    for (const auto& target : targets) {
      if (still_subscribed(target.id)) target.observer->on_update(update);
    }
  }

  void commit(const SourceState& next, std::optional<CommandId> cause) {
    auto& current = state.source(next.slot);
    if (current == next) return;
    current = next;
    emit(SourceChanged{next}, cause);
  }
  void commit(const SceneState& next, std::optional<CommandId> cause) {
    if (state.scene == next) return;
    state.scene = next;
    emit(SceneChanged{next}, cause);
  }
  void commit(const RecordingState& next, std::optional<CommandId> cause) {
    if (state.recording == next) return;
    state.recording = next;
    emit(RecordingChanged{next}, cause);
  }
  void commit(const StreamState& next, std::optional<CommandId> cause) {
    if (state.stream == next) return;
    state.stream = next;
    emit(StreamChanged{next}, cause);
  }

  void reject(CommandId cause, std::string message) {
    emit(CommandRejected{Reason{ErrorKind::Rejected, redact(std::move(message), stream_key)}},
         cause);
  }

  std::optional<const char*> output_blocker() const {
    if (!scene_visibility(state).any()) {
      return "Select an available video source for the current layout first";
    }
    return std::nullopt;
  }

  // ---- command handling --------------------------------------------------

  void execute(CommandId id, const ListSources& c) {
    emit(SourcesListed{c.slot, capture(c.slot).list_sources(c.slot)}, id);
  }

  void execute(CommandId id, const SelectSource& c) {
    if (c.slot != SourceSlot::Screen && !c.device_id) {
      return reject(id, "A device must be chosen for this source");
    }
    auto next = state.source(c.slot);
    if (next.pending_session) capture(c.slot).close(next.pending_session);  // superseded
    const SessionId session = new_session();
    next.pending_session = session;
    next.reason.reset();
    if (next.status != SourceStatus::Active) {
      next.status = SourceStatus::Opening;
      next.descriptor.reset();
    }
    commit(next, id);
    capture(c.slot).open(OpenRequest{c.slot, session, c.device_id}, capture_sink);
  }

  void execute(CommandId id, const RemoveSource& c) {
    auto next = state.source(c.slot);
    if (next.pending_session) capture(c.slot).close(next.pending_session);
    if (next.session) capture(c.slot).close(next.session);
    SourceState cleared;
    cleared.slot = c.slot;
    commit(cleared, id);
  }

  void execute(CommandId id, const SetLayout& c) {
    auto next = state.scene;
    next.layout = c.layout;
    commit(next, id);
  }

  void execute(CommandId id, const SetMicGain& c) {
    if (!std::isfinite(c.gain) || c.gain < 0.0f || c.gain > MicSettings::kMaxGain) {
      return reject(id, "Microphone gain is out of range");
    }
    auto next = state.scene;
    next.mic.gain = c.gain;
    commit(next, id);
  }

  void execute(CommandId id, const SetMicMuted& c) {
    auto next = state.scene;
    next.mic.muted = c.muted;
    commit(next, id);
  }

  void execute(CommandId id, const SetRecordingLocation& c) {
    if (recording_busy(state.recording.phase)) {
      return reject(id, "The save location cannot change during a recording");
    }
    if (c.location.empty()) return reject(id, "The save location is empty");
    auto next = state.recording;
    next.location = c.location;
    commit(next, id);
  }

  void execute(CommandId id, const SetDestination& c) {
    if (stream_busy(state.stream.phase)) {
      return reject(id, "The destination cannot change during a stream");
    }
    stream_key = c.key;
    auto next = state.stream;
    next.destination.endpoint = c.endpoint;
    next.destination.key_set = !c.key.empty();
    next.destination.masked_key = c.key.empty() ? "" : kKeyMask;
    commit(next, id);
  }

  void execute(CommandId id, const StartRecording&) {
    auto next = state.recording;
    if (recording_busy(next.phase)) return reject(id, "A recording is already in progress");
    if (next.location.empty()) return reject(id, "Choose a save location first");
    if (auto blocker = output_blocker()) return reject(id, *blocker);
    next.phase = RecordingPhase::Starting;
    next.session = new_session();
    next.saved_path.reset();
    next.partial_path.reset();
    next.reason.reset();
    next.since = clock.now();
    commit(next, id);
    adapters.recording.start(RecordingRequest{next.session, next.location}, recording_sink);
  }

  void execute(CommandId id, const StopRecording&) {
    auto next = state.recording;
    if (next.phase != RecordingPhase::Starting && next.phase != RecordingPhase::Recording) {
      return reject(id, "No recording is in progress");
    }
    next.phase = RecordingPhase::Finalizing;
    next.since = clock.now();
    commit(next, id);
    adapters.recording.stop(next.session);
  }

  void execute(CommandId id, const StartStreaming&) {
    auto next = state.stream;
    if (stream_busy(next.phase)) return reject(id, "A stream is already in progress");
    if (!has_rtmp_scheme(next.destination.endpoint)) {
      return reject(id, "Enter an rtmp:// or rtmps:// endpoint");
    }
    if (stream_key.empty()) return reject(id, "Enter the stream key");
    if (auto blocker = output_blocker()) return reject(id, *blocker);
    next.phase = StreamPhase::Connecting;
    next.session = new_session();
    next.reason.reset();
    next.since = clock.now();
    commit(next, id);
    adapters.streaming.start(StreamRequest{next.session, next.destination.endpoint, stream_key},
                             stream_sink);
  }

  void execute(CommandId id, const StopStreaming&) {
    auto next = state.stream;
    if (next.phase != StreamPhase::Connecting && next.phase != StreamPhase::Live) {
      return reject(id, "No stream is in progress");
    }
    next.phase = StreamPhase::Stopping;
    next.since = clock.now();
    commit(next, id);
    adapters.streaming.stop(next.session);
  }

  // ---- capture events ----------------------------------------------------

  std::optional<SourceSlot> slot_with_pending(SessionId session) const {
    if (!session) return std::nullopt;
    for (auto slot : kAllSlots) {
      if (state.source(slot).pending_session == session) return slot;
    }
    return std::nullopt;
  }

  std::optional<SourceSlot> slot_with_active(SessionId session) const {
    if (!session) return std::nullopt;
    for (auto slot : kAllSlots) {
      if (state.source(slot).session == session) return slot;
    }
    return std::nullopt;
  }

  // A pending open ended without success. A replacement leaves the current
  // source in place; a first open falls back to `fallback`.
  void pending_ended(SourceSlot slot, SourceStatus fallback, Reason reason) {
    auto next = state.source(slot);
    next.pending_session = {};
    next.reason = std::move(reason);
    if (next.status == SourceStatus::Opening) {
      next.status = fallback;
      next.descriptor.reset();
    }
    commit(next, std::nullopt);
  }

  // The active capture ended. If a replacement is already opening, keep
  // waiting for it.
  void active_ended(SourceSlot slot, SourceStatus status, Reason reason) {
    auto next = state.source(slot);
    next.session = {};
    next.reason = std::move(reason);
    next.status = next.pending_session ? SourceStatus::Opening : status;
    commit(next, std::nullopt);
  }

  void on(const CaptureOpened& e) {
    const auto slot = slot_with_pending(e.session);
    if (!slot) return;  // replaced, removed, or unknown session
    auto next = state.source(*slot);
    if (next.session) capture(*slot).close(next.session);  // the replaced source
    next.session = e.session;
    next.pending_session = {};
    next.status = SourceStatus::Active;
    next.descriptor = e.descriptor;
    next.descriptor->slot = *slot;
    next.reason.reset();
    commit(next, std::nullopt);
  }

  void on(const CaptureCancelled& e) {
    if (const auto slot = slot_with_pending(e.session)) {
      pending_ended(*slot, SourceStatus::Disabled,
                    Reason{ErrorKind::Cancelled, "Selection cancelled"});
    }
  }

  void on(const CaptureFailed& e) {
    if (const auto slot = slot_with_pending(e.session)) {
      pending_ended(*slot, SourceStatus::Failed, e.reason);
    } else if (const auto active = slot_with_active(e.session)) {
      active_ended(*active, SourceStatus::Failed, e.reason);
    }
  }

  void on(const CaptureLost& e) {
    if (const auto slot = slot_with_pending(e.session)) {
      pending_ended(*slot, SourceStatus::Failed, e.reason);
    } else if (const auto active = slot_with_active(e.session)) {
      active_ended(*active, SourceStatus::Unavailable, e.reason);
    }
  }

  // ---- recording events --------------------------------------------------

  void on(const RecordingStarted& e) {
    auto next = state.recording;
    if (e.session != next.session || next.phase != RecordingPhase::Starting) return;
    next.phase = RecordingPhase::Recording;
    next.since = clock.now();
    commit(next, std::nullopt);
  }

  void on(const RecordingSaved& e) {
    auto next = state.recording;
    if (e.session != next.session || next.phase != RecordingPhase::Finalizing) return;
    next.phase = RecordingPhase::Saved;
    next.saved_path = e.path;
    next.since = clock.now();
    commit(next, std::nullopt);
  }

  void on(const RecordingFailed& e) {
    auto next = state.recording;
    if (e.session != next.session || !recording_busy(next.phase)) return;
    next.phase = RecordingPhase::Failed;
    next.reason = e.reason;
    next.partial_path = e.partial_path;
    next.since = clock.now();
    commit(next, std::nullopt);
  }

  // ---- stream events -----------------------------------------------------

  void on(const StreamLive& e) {
    auto next = state.stream;
    if (e.session != next.session || next.phase != StreamPhase::Connecting) return;
    next.phase = StreamPhase::Live;
    next.since = clock.now();
    commit(next, std::nullopt);
  }

  void on(const StreamStopped& e) {
    auto next = state.stream;
    if (e.session != next.session || next.phase != StreamPhase::Stopping) return;
    next.phase = StreamPhase::Idle;
    next.since = clock.now();
    commit(next, std::nullopt);
  }

  void on(const StreamFailed& e) {
    auto next = state.stream;
    if (e.session != next.session || !stream_busy(next.phase)) return;
    next.phase = StreamPhase::Failed;
    next.reason = Reason{e.reason.kind, redact(e.reason.message, stream_key)};
    next.since = clock.now();
    commit(next, std::nullopt);
  }

  // ---- dispatch ----------------------------------------------------------

  void process(Item& item) {
    std::visit(Overloaded{
                   [&](CommandItem& c) {
                     std::visit([&](const auto& cmd) { execute(c.id, cmd); }, c.command);
                   },
                   [&](const auto& event) { on(event); },
               },
               item);
  }

  std::size_t pump() {
    if (pumping) return 0;
    struct Guard {
      bool& flag;
      explicit Guard(bool& f) : flag(f) { flag = true; }
      ~Guard() { flag = false; }
    } guard(pumping);

    std::size_t processed = 0;
    for (;;) {
      Item item;
      {
        std::lock_guard lock(inbox_mutex);
        if (inbox.empty()) break;
        item = std::move(inbox.front());
        inbox.pop_front();
      }
      process(item);
      ++processed;
    }
    return processed;
  }

  void shutdown() {
    for (auto slot : kAllSlots) {
      const auto current = state.source(slot);
      if (current.pending_session) capture(slot).close(current.pending_session);
      if (current.session) capture(slot).close(current.session);
      SourceState cleared;
      cleared.slot = slot;
      commit(cleared, std::nullopt);
    }
  }
};

Core::Core(CoreAdapters adapters, Clock& clock)
    : impl_(std::make_unique<Impl>(adapters, clock)) {}

Core::~Core() = default;

CommandId Core::submit(Command command) { return impl_->submit(std::move(command)); }

void Core::set_wake_handler(std::function<void()> handler) {
  std::lock_guard lock(impl_->inbox_mutex);
  impl_->wake = std::move(handler);
}

std::size_t Core::pump() { return impl_->pump(); }

SubscriptionId Core::subscribe(StateObserver& observer) {
  const SubscriptionId id{++impl_->last_subscription};
  impl_->subscribers.push_back({id, &observer});
  observer.on_snapshot(impl_->state);
  return id;
}

void Core::unsubscribe(SubscriptionId subscription) {
  auto& subs = impl_->subscribers;
  subs.erase(std::remove_if(subs.begin(), subs.end(),
                            [&](const Impl::Subscriber& s) { return s.id == subscription; }),
             subs.end());
}

Snapshot Core::snapshot() const { return impl_->state; }

CaptureEvents& Core::capture_events() { return impl_->capture_sink; }
RecordingEvents& Core::recording_events() { return impl_->recording_sink; }
StreamEvents& Core::stream_events() { return impl_->stream_sink; }

void Core::shutdown() { impl_->shutdown(); }

}  // namespace obsunix
