#include "obsunix/core.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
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
struct StreamReconnecting { SessionId session; Reason reason; };
struct StreamStopped { SessionId session; };
struct StreamFailed { SessionId session; Reason reason; };

using Item = std::variant<CommandItem, CaptureOpened, CaptureCancelled,
                          CaptureFailed, CaptureLost, RecordingStarted,
                          RecordingSaved, RecordingFailed, StreamLive,
                          StreamStopped, StreamFailed, StreamReconnecting>;

bool recording_busy(RecordingPhase p) {
  return p == RecordingPhase::Starting || p == RecordingPhase::Recording ||
         p == RecordingPhase::Finalizing;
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
    void reconnecting(SessionId s, Reason r) override {
      impl.post(StreamReconnecting{s, std::move(r)});
    }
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

  // Stands in when the host wired no system-audio capture.
  struct NoSystemAudio final : CaptureAdapter {
    std::vector<SourceDescriptor> list_sources(SourceSlot) override { return {}; }
    void open(const OpenRequest& request, CaptureEvents& events) override {
      events.failed(request.session, {ErrorKind::Unavailable,
                                      "System audio capture is not available in this build"});
    }
    void close(SessionId) override {}
  };

  CoreAdapters adapters;
  NoSystemAudio no_system_audio;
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
  // Secrets by DestinationId: never copied into state, updates, or messages.
  std::map<std::uint64_t, std::string> destination_keys;
  std::uint64_t last_scene = 0;
  std::uint64_t last_overlay = 0;
  struct SceneEdit {
    std::vector<Scene> scenes;
    SceneId active;
  };
  std::deque<SceneEdit> undo, redo;
  std::uint64_t last_gesture = 0;
  std::uint64_t last_destination = 0;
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
      case SourceSlot::SystemAudio:
        return adapters.system_audio ? *adapters.system_audio : no_system_audio;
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
  void publish_scene(std::optional<CommandId> cause) {
    state.scene.can_undo = !undo.empty();
    state.scene.can_redo = !redo.empty();
    emit(SceneChanged{state.scene}, cause);
  }

  void commit(SceneState& next, std::optional<CommandId> cause, std::uint64_t gesture = 0) {
    if (state.scene == next) return;
    // Selection and shared audio controls are not edits. Move the old scene
    // list into history rather than copying it for every pointer motion.
    if (state.scene.scenes != next.scenes) {
      if (!gesture || gesture != last_gesture) {
        undo.push_back({std::move(state.scene.scenes), state.scene.active});
        if (undo.size() > 100) undo.pop_front();
      } else if (undo.back().scenes == next.scenes) {
        undo.pop_back();  // Escape or dragging back to the starting point
        gesture = 0;
      }
      last_gesture = gesture;
      redo.clear();
    } else if (state.scene.active != next.active) {
      last_gesture = 0;
    }
    state.scene = std::move(next);
    publish_scene(cause);
  }

  void step_history(CommandId id, std::deque<SceneEdit>& from, std::deque<SceneEdit>& to) {
    if (from.empty()) return;
    auto& current = state.scene;
    to.push_back({std::move(current.scenes), current.active});
    current.scenes = std::move(from.back().scenes);
    current.active = from.back().active;
    current.layout = current.active_scene()->layout;
    from.pop_back();
    last_gesture = 0;
    publish_scene(id);
  }
  void commit(const RecordingState& next, std::optional<CommandId> cause) {
    if (state.recording == next) return;
    state.recording = next;
    emit(RecordingChanged{next}, cause);
  }

  // Removes every stored stream key from a message.
  std::string scrub(std::string message) const {
    for (const auto& [id, key] : destination_keys) message = redact(std::move(message), key);
    return message;
  }

  void reject(CommandId cause, std::string message) {
    emit(CommandRejected{Reason{ErrorKind::Rejected, scrub(std::move(message))}}, cause);
  }

  // ---- scenes ------------------------------------------------------------

  static Scene make_scene(SceneId id, std::string name) {
    Scene scene;
    scene.id = id;
    scene.name = std::move(name);
    apply_preset(scene, Layout::ScreenOnly);
    return scene;
  }

  // Text or a path: something to show, bounded, on one line.
  static bool usable_content(const std::string& content) {
    return content.find_first_not_of(' ') != std::string::npos &&
           content.size() <= kMaxOverlayText &&
           std::none_of(content.begin(), content.end(),
                        [](char c) { return static_cast<unsigned char>(c) < 0x20; });
  }

  static bool usable(const Scene& scene) {
    if (!scene.id || scene.name.empty()) return false;
    for (const auto& canvas : scene.canvases) {
      const auto a = canvas.layers[0].slot;
      const auto b = canvas.layers[1].slot;
      if (a == b || !has_picture(a) || !has_picture(b)) return false;
      for (const auto& layer : canvas.layers) {
        if (!is_valid(layer.rect)) return false;
      }
    }
    if (scene.overlays.size() > kMaxOverlays) return false;
    for (const auto& o : scene.overlays) {
      if (!o.id || scene.overlay(o.id) != &o || !usable_content(o.content)) return false;
      for (const auto& box : o.canvases) {
        if (!is_valid(box.rect)) return false;
      }
    }
    return true;
  }

  void restore_scenes(std::vector<Scene> saved, SceneId active) {
    for (auto& scene : saved) {
      if (!usable(scene) || state.scene.find(scene.id)) continue;
      last_scene = std::max(last_scene, scene.id.value);
      for (const auto& o : scene.overlays) last_overlay = std::max(last_overlay, o.id.value);
      state.scene.scenes.push_back(std::move(scene));
    }
    if (state.scene.scenes.empty()) {
      state.scene.scenes.push_back(make_scene(SceneId{++last_scene}, "Scene 1"));
    }
    state.scene.active =
        state.scene.find(active) ? active : state.scene.scenes.front().id;
    state.scene.layout = state.scene.active_scene()->layout;
  }

  static auto scene_position(SceneState& s, SceneId id) {
    return std::find_if(s.scenes.begin(), s.scenes.end(),
                        [&](const Scene& scene) { return scene.id == id; });
  }

  // Applies `edit` to one scene of a copy of the scene state and publishes it.
  template <class Edit>
  void edit_scene(CommandId cause, SceneId id, Edit edit, std::uint64_t gesture = 0) {
    auto next = state.scene;
    const auto it = scene_position(next, id);
    if (it == next.scenes.end()) return reject(cause, "That scene does not exist");
    edit(*it);
    next.layout = next.active_scene()->layout;
    commit(next, cause, gesture);
  }

  // ---- destinations ------------------------------------------------------

  DestinationState* find_destination(DestinationId id) {
    for (auto& d : state.destinations) {
      if (d.id == id) return &d;
    }
    return nullptr;
  }

  DestinationState* destination_of_session(SessionId session) {
    if (!session) return nullptr;
    for (auto& d : state.destinations) {
      if (d.session == session) return &d;
    }
    return nullptr;
  }

  void emit_destinations(std::optional<CommandId> cause) {
    emit(DestinationsChanged{state.destinations, state.broadcasting}, cause);
  }

  static void set_view(DestinationState& d, const std::string& endpoint, const std::string& key) {
    d.destination.endpoint = endpoint;
    d.destination.key_set = !key.empty();
    d.destination.masked_key = key.empty() ? "" : kKeyMask;
  }

  std::optional<const char*> destination_blocker(const DestinationState& d) const {
    if (!has_rtmp_scheme(d.destination.endpoint)) return "Enter an rtmp:// or rtmps:// endpoint";
    const auto key = destination_keys.find(d.id.value);
    if (key == destination_keys.end() || key->second.empty()) return "Enter the stream key";
    if (!scene_visibility(state, d.canvas).any()) {
      return "Select an available video source for this canvas first";
    }
    return std::nullopt;
  }

  // Starts the destination, or marks it Failed with why it cannot. The state is
  // published before the adapter is called.
  void start_destination(DestinationId id, std::optional<CommandId> cause) {
    DestinationState& d = *find_destination(id);
    d.since = clock.now();
    d.reason.reset();
    if (const auto blocker = destination_blocker(d)) {
      d.phase = StreamPhase::Failed;
      d.session = {};
      d.reason = Reason{ErrorKind::Rejected, *blocker};
      return emit_destinations(cause);
    }
    d.phase = StreamPhase::Connecting;
    d.session = new_session();
    const StreamRequest request{d.session, d.destination.endpoint, destination_keys[id.value],
                                d.id, d.canvas};
    emit_destinations(cause);
    adapters.streaming.start(request, stream_sink);
  }

  void stop_destination(DestinationId id, std::optional<CommandId> cause) {
    DestinationState& d = *find_destination(id);
    if (!d.busy() || d.phase == StreamPhase::Stopping) return;
    d.phase = StreamPhase::Stopping;
    d.reason.reset();
    d.since = clock.now();
    const SessionId session = d.session;
    emit_destinations(cause);
    adapters.streaming.stop(session);
  }

  std::vector<DestinationId> destination_ids() const {
    std::vector<DestinationId> ids;
    for (const auto& d : state.destinations) ids.push_back(d.id);
    return ids;
  }

  std::optional<const char*> output_blocker() const {
    if (!scene_visibility(state).any()) {
      return "Select an available video source for the current scene first";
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

  void execute(CommandId id, const UndoSceneEdit&) { step_history(id, undo, redo); }
  void execute(CommandId id, const RedoSceneEdit&) { step_history(id, redo, undo); }

  void execute(CommandId id, const SetLayout& c) {
    edit_scene(id, state.scene.active, [&](Scene& scene) { apply_preset(scene, c.layout); });
  }

  void execute(CommandId id, const CreateScene& c) {
    if (c.name.empty()) return reject(id, "Name the scene");
    auto next = state.scene;
    next.scenes.push_back(make_scene(SceneId{++last_scene}, c.name));
    next.active = next.scenes.back().id;
    next.layout = next.scenes.back().layout;
    commit(next, id);
  }

  void execute(CommandId id, const DuplicateScene& c) {
    if (c.name.empty()) return reject(id, "Name the scene");
    auto next = state.scene;
    const auto it = scene_position(next, c.scene);
    if (it == next.scenes.end()) return reject(id, "That scene does not exist");
    Scene copy = *it;
    copy.id = SceneId{++last_scene};
    copy.name = c.name;
    next.active = copy.id;
    next.layout = copy.layout;
    next.scenes.insert(it + 1, std::move(copy));
    commit(next, id);
  }

  void execute(CommandId id, const RenameScene& c) {
    if (c.name.empty()) return reject(id, "Name the scene");
    edit_scene(id, c.scene, [&](Scene& scene) { scene.name = c.name; });
  }

  void execute(CommandId id, const RemoveScene& c) {
    auto next = state.scene;
    const auto it = scene_position(next, c.scene);
    if (it == next.scenes.end()) return reject(id, "That scene does not exist");
    if (next.scenes.size() == 1) return reject(id, "The last scene cannot be removed");
    const auto after = next.scenes.erase(it);
    if (next.active == c.scene) {
      next.active = after == next.scenes.end() ? next.scenes.back().id : after->id;
      next.layout = next.active_scene()->layout;
    }
    commit(next, id);
  }

  void execute(CommandId id, const SelectScene& c) {
    auto next = state.scene;
    const Scene* scene = next.find(c.scene);
    if (!scene) return reject(id, "That scene does not exist");
    next.active = c.scene;
    next.layout = scene->layout;
    commit(next, id);
  }

  void execute(CommandId id, const SetLayer& c) {
    if (!has_picture(c.slot)) return reject(id, "Audio sources have no layer");
    if (!is_valid(c.rect)) return reject(id, "The layer position or size is out of range");
    edit_scene(id, c.scene, [&](Scene& scene) {
      auto& layer = scene.canvas(c.canvas).layer(c.slot);
      layer.rect = c.rect;
      layer.visible = c.visible;
    }, c.gesture);
  }

  void execute(CommandId id, const SetLayerOnTop& c) {
    if (!has_picture(c.slot)) return reject(id, "Audio sources have no layer");
    edit_scene(id, c.scene, [&](Scene& scene) {
      auto& layers = scene.canvas(c.canvas).layers;
      if ((layers[1].slot == c.slot) != c.on_top) std::swap(layers[0], layers[1]);
    });
  }

  void execute(CommandId id, const AddOverlay& c) {
    if (!usable_content(c.content)) {
      return reject(id, c.kind == OverlayKind::Text ? "Write the text of the overlay"
                                                    : "Choose an image file");
    }
    const Scene* scene = state.scene.find(c.scene);
    if (scene && scene->overlays.size() >= kMaxOverlays) {
      return reject(id, "This scene has no room for another overlay");
    }
    edit_scene(id, c.scene, [&](Scene& edited) {
      Overlay o;
      o.id = OverlayId{++last_overlay};
      o.kind = c.kind;
      o.content = c.content;
      o.color = c.color;
      o.backdrop = c.backdrop;
      for (auto canvas : kAllCanvases) {
        // Beside the ones already there, not on top of them: text stacks
        // upwards, pictures downwards.
        OverlayBox box = default_overlay_box(c.kind, canvas);
        const float step = (box.rect.height + 0.02f) * (c.kind == OverlayKind::Text ? -1 : 1);
        const auto taken = [&] {
          return std::any_of(edited.overlays.begin(), edited.overlays.end(), [&](const Overlay& x) {
            return x.box(canvas).rect == box.rect;
          });
        };
        while (taken() && box.rect.y + step >= 0 && box.rect.y + step + box.rect.height <= 1) {
          box.rect.y += step;
        }
        o.box(canvas) = box;
      }
      edited.overlays.push_back(std::move(o));
    });
  }

  // The scene of an overlay command, or null after rejecting it.
  const Scene* scene_with_overlay(CommandId cause, SceneId scene, OverlayId overlay) {
    const Scene* found = state.scene.find(scene);
    if (found && found->overlay(overlay)) return found;
    reject(cause, "That overlay does not exist");
    return nullptr;
  }

  void execute(CommandId id, const UpdateOverlay& c) {
    if (!scene_with_overlay(id, c.scene, c.overlay)) return;
    if (!usable_content(c.content)) return reject(id, "The overlay would be empty");
    edit_scene(id, c.scene, [&](Scene& scene) {
      Overlay& o = *scene.overlay(c.overlay);
      o.content = c.content;
      o.color = c.color;
      o.backdrop = c.backdrop;
    });
  }

  void execute(CommandId id, const SetOverlayBox& c) {
    if (!scene_with_overlay(id, c.scene, c.overlay)) return;
    if (!is_valid(c.rect)) return reject(id, "The overlay position or size is out of range");
    edit_scene(id, c.scene, [&](Scene& scene) {
      scene.overlay(c.overlay)->box(c.canvas) = {c.rect, c.visible};
    }, c.gesture);
  }

  void execute(CommandId id, const RemoveOverlay& c) {
    if (!scene_with_overlay(id, c.scene, c.overlay)) return;
    edit_scene(id, c.scene, [&](Scene& scene) {
      std::erase_if(scene.overlays, [&](const Overlay& o) { return o.id == c.overlay; });
    });
  }

  void execute(CommandId id, const AddDestination& c) {
    if (c.name.empty()) return reject(id, "Name the destination");
    DestinationState d;
    d.id = DestinationId{++last_destination};
    d.name = c.name;
    d.canvas = c.canvas;
    set_view(d, c.endpoint, c.key);
    destination_keys[d.id.value] = c.key;
    state.destinations.push_back(d);
    if (!state.broadcasting) return emit_destinations(id);
    start_destination(d.id, id);
  }

  void execute(CommandId id, const UpdateDestination& c) {
    DestinationState* d = find_destination(c.destination);
    if (!d) return reject(id, "That destination does not exist");
    if (d->busy()) return reject(id, "Stop this destination before changing it");
    if (c.name.empty()) return reject(id, "Name the destination");
    auto& key = destination_keys[c.destination.value];
    if (c.key) key = *c.key;
    d->name = c.name;
    d->canvas = c.canvas;
    set_view(*d, c.endpoint, key);
    d->phase = StreamPhase::Idle;
    d->reason.reset();
    emit_destinations(id);
  }

  void execute(CommandId id, const RemoveDestination& c) {
    const DestinationState* d = find_destination(c.destination);
    if (!d) return reject(id, "That destination does not exist");
    if (d->busy()) return reject(id, "Stop this destination before removing it");
    std::erase_if(state.destinations,
                  [&](const DestinationState& x) { return x.id == c.destination; });
    destination_keys.erase(c.destination.value);
    emit_destinations(id);
  }

  void execute(CommandId id, const SetDestinationEnabled& c) {
    DestinationState* d = find_destination(c.destination);
    if (!d) return reject(id, "That destination does not exist");
    if (d->enabled == c.enabled) return;
    d->enabled = c.enabled;
    if (c.enabled) {
      // Re-enabled while still stopping: it restarts when the stop completes.
      if (state.broadcasting && !d->busy()) return start_destination(c.destination, id);
      return emit_destinations(id);
    }
    emit_destinations(id);
    stop_destination(c.destination, id);
  }

  void execute(CommandId id, const StartBroadcast&) {
    if (state.broadcasting) return reject(id, "The broadcast is already running");
    const bool any = std::any_of(
        state.destinations.begin(), state.destinations.end(),
        [&](const DestinationState& d) { return d.enabled && !destination_blocker(d); });
    if (!any) {
      for (const auto& d : state.destinations) {
        if (!d.enabled) continue;
        if (const auto blocker = destination_blocker(d)) return reject(id, *blocker);
      }
      return reject(id, "Enable at least one destination");
    }
    state.broadcasting = true;
    emit_destinations(id);
    for (const auto destination : destination_ids()) {
      const DestinationState* d = find_destination(destination);
      if (d && d->enabled && !d->busy()) start_destination(destination, id);
    }
  }

  void execute(CommandId id, const StopBroadcast&) {
    if (!state.broadcasting) return reject(id, "No broadcast is running");
    state.broadcasting = false;
    emit_destinations(id);
    for (const auto destination : destination_ids()) stop_destination(destination, id);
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

  void execute(CommandId id, const SetMicNoiseSuppression& c) {
    auto next = state.scene;
    next.mic.noise_suppression = c.enabled;
    commit(next, id);
  }

  void execute(CommandId id, const SetSystemGain& c) {
    if (!std::isfinite(c.gain) || c.gain < 0.0f || c.gain > MicSettings::kMaxGain) {
      return reject(id, "System audio volume is out of range");
    }
    auto next = state.scene;
    next.system_audio.gain = c.gain;
    commit(next, id);
  }

  void execute(CommandId id, const SetSystemMuted& c) {
    auto next = state.scene;
    next.system_audio.muted = c.muted;
    commit(next, id);
  }

  void execute(CommandId id, const SetVideoSettings& c) {
    const auto& v = c.settings;
    if (std::find(kFrameRates.begin(), kFrameRates.end(), v.fps) == kFrameRates.end() ||
        std::find(kResolutions.begin(), kResolutions.end(), v.resolution) == kResolutions.end() ||
        (v.bitrate_kbps != 0 && (v.bitrate_kbps < VideoSettings::kMinBitrateKbps ||
                                 v.bitrate_kbps > VideoSettings::kMaxBitrateKbps))) {
      return reject(id, "Unsupported video settings");
    }
    if (v == state.video) return;
    const bool streaming =
        state.broadcasting || std::any_of(state.destinations.begin(), state.destinations.end(),
                                          [](const DestinationState& d) { return d.busy(); });
    if (streaming || recording_busy(state.recording.phase)) {
      return reject(id, "Stop recording and broadcasting before changing the video settings");
    }
    state.video = v;
    emit(VideoChanged{v}, id);
  }

  void execute(CommandId id, const RestoreStreamKey& c) {
    DestinationState* d = find_destination(c.destination);
    if (!d || c.key.empty() || d->destination.key_set || d->busy()) return;
    destination_keys[c.destination.value] = c.key;
    set_view(*d, d->destination.endpoint, c.key);
    d->phase = StreamPhase::Idle;
    d->reason.reset();
    emit_destinations(id);
    if (state.broadcasting && d->enabled) start_destination(c.destination, id);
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
    DestinationState* d = destination_of_session(e.session);
    if (!d || (d->phase != StreamPhase::Connecting && d->phase != StreamPhase::Reconnecting)) {
      return;
    }
    d->phase = StreamPhase::Live;
    d->reason.reset();
    d->since = clock.now();
    emit_destinations(std::nullopt);
  }

  void on(const StreamReconnecting& e) {
    DestinationState* d = destination_of_session(e.session);
    if (!d || (d->phase != StreamPhase::Live && d->phase != StreamPhase::Reconnecting)) return;
    const Reason reason{e.reason.kind, scrub(e.reason.message)};
    if (d->phase == StreamPhase::Reconnecting && d->reason == reason) return;
    if (d->phase == StreamPhase::Live) d->since = clock.now();
    d->phase = StreamPhase::Reconnecting;
    d->reason = reason;
    emit_destinations(std::nullopt);
  }

  void on(const StreamStopped& e) {
    DestinationState* d = destination_of_session(e.session);
    if (!d || d->phase != StreamPhase::Stopping) return;
    d->phase = StreamPhase::Idle;
    d->since = clock.now();
    if (state.broadcasting && d->enabled) return start_destination(d->id, std::nullopt);
    emit_destinations(std::nullopt);
  }

  void on(const StreamFailed& e) {
    DestinationState* d = destination_of_session(e.session);
    if (!d || !d->busy()) return;
    d->phase = StreamPhase::Failed;
    d->reason = Reason{e.reason.kind, scrub(e.reason.message)};
    d->since = clock.now();
    emit_destinations(std::nullopt);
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

Core::Core(CoreAdapters adapters, Clock& clock, std::vector<Scene> scenes, SceneId active)
    : impl_(std::make_unique<Impl>(adapters, clock)) {
  impl_->restore_scenes(std::move(scenes), active);
}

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

std::string Core::stream_key(DestinationId destination) const {
  const auto it = impl_->destination_keys.find(destination.value);
  return it == impl_->destination_keys.end() ? std::string{} : it->second;
}

CaptureEvents& Core::capture_events() { return impl_->capture_sink; }
RecordingEvents& Core::recording_events() { return impl_->recording_sink; }
StreamEvents& Core::stream_events() { return impl_->stream_sink; }

void Core::shutdown() { impl_->shutdown(); }

}  // namespace obsunix
