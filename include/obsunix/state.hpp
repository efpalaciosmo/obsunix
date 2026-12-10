#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "obsunix/ids.hpp"
#include "obsunix/media.hpp"
#include "obsunix/scene.hpp"
#include "obsunix/types.hpp"

namespace obsunix {

// ------------------------------------------------------------- sources ----

enum class SourceStatus : std::uint8_t {
  Disabled,     // nothing selected
  Opening,      // selecting or opening, nothing active yet
  Active,       // delivering media
  Unavailable,  // the input went away; select again
  Failed,       // the open failed or was denied; select again
};

struct SourceState {
  SourceSlot slot = SourceSlot::Screen;
  SourceStatus status = SourceStatus::Disabled;
  // Session of the capture that is Active now; unset in every other status.
  SessionId session;
  // An open or replacement still in flight. With status Active this means the
  // current source keeps running until the new one opens.
  SessionId pending_session;
  // Last known source. Kept after loss so the UI can say what ended.
  std::optional<SourceDescriptor> descriptor;
  // Outcome of the last attempt that did not succeed, or why the input was
  // lost. Cleared when a selection succeeds or a new one starts. With status
  // Active it is advisory (e.g. a canceled replacement).
  std::optional<Reason> reason;

  bool replacement_pending() const noexcept {
    return status == SourceStatus::Active && static_cast<bool>(pending_session);
  }
  bool operator==(const SourceState&) const = default;
};

// --------------------------------------------------------------- scene ----

struct SceneState {
  Layout layout = Layout::ScreenOnly;  // the active scene's preset
  MicSettings mic;                     // shared by every scene
  std::vector<Scene> scenes;           // in user order; never empty in a core
  SceneId active;                      // the scene being composed

  const Scene* find(SceneId id) const noexcept {
    for (const auto& scene : scenes) {
      if (scene.id == id) return &scene;
    }
    return nullptr;
  }
  const Scene* active_scene() const noexcept { return find(active); }

  bool operator==(const SceneState&) const = default;
};

// ------------------------------------------------------------- outputs ----

enum class RecordingPhase : std::uint8_t {
  Idle, Starting, Recording, Finalizing, Saved, Failed,
};

struct RecordingState {
  RecordingPhase phase = RecordingPhase::Idle;
  SessionId session;                                 // current or last session
  std::filesystem::path location;                    // chosen save location
  std::optional<std::filesystem::path> saved_path;   // set in Saved
  std::optional<std::filesystem::path> partial_path; // set in Failed if a file exists
  std::optional<Reason> reason;                      // set in Failed
  MediaTime since{};                                 // media time of last phase change

  bool operator==(const RecordingState&) const = default;
};

// Reconnecting: a destination that was live lost its connection and the adapter
// is trying again on its own.
enum class StreamPhase : std::uint8_t {
  Idle, Connecting, Live, Stopping, Failed, Reconnecting,
};

// The stream key is never part of observable state.
struct DestinationView {
  std::string endpoint;
  bool key_set = false;
  std::string masked_key;  // fixed-length mask; does not reveal the key length

  bool operator==(const DestinationView&) const = default;
};

struct StreamState {
  StreamPhase phase = StreamPhase::Idle;
  SessionId session;
  DestinationView destination;
  std::optional<Reason> reason;  // set in Failed
  MediaTime since{};

  bool operator==(const StreamState&) const = default;
};

// -------------------------------------------------------- destinations ----

struct DestinationState {
  DestinationId id;
  std::string name;
  CanvasId canvas = CanvasId::Horizontal;
  bool enabled = true;  // takes part in the broadcast
  DestinationView destination;
  StreamPhase phase = StreamPhase::Idle;
  SessionId session;             // current or last session
  std::optional<Reason> reason;  // set in Failed and Reconnecting
  MediaTime since{};

  // True while a session of this destination exists in the adapter.
  bool busy() const noexcept {
    return phase != StreamPhase::Idle && phase != StreamPhase::Failed;
  }
  bool operator==(const DestinationState&) const = default;
};

// ------------------------------------------------------------ snapshot ----

// Complete observable state. `sequence` counts updates since construction, so
// a snapshot at sequence N plus every update with sequence > N reproduces the
// current state exactly.
struct Snapshot {
  std::uint64_t sequence = 0;
  SceneState scene;
  std::array<SourceState, 3> sources;
  RecordingState recording;
  StreamState stream;  // single destination; superseded by `destinations`
  std::vector<DestinationState> destinations;
  // Between StartBroadcast and StopBroadcast, whatever each destination does.
  bool broadcasting = false;

  const DestinationState* destination(DestinationId id) const noexcept {
    for (const auto& d : destinations) {
      if (d.id == id) return &d;
    }
    return nullptr;
  }

  Snapshot() {
    for (auto slot : kAllSlots) sources[slot_index(slot)].slot = slot;
  }

  SourceState& source(SourceSlot slot) noexcept { return sources[slot_index(slot)]; }
  const SourceState& source(SourceSlot slot) const noexcept {
    return sources[slot_index(slot)];
  }

  // True when neither output is starting, running, connecting, or finishing.
  // The app may exit once this holds after the shutdown action.
  bool outputs_idle() const noexcept;

  bool operator==(const Snapshot&) const = default;
};

// Which video sources the selected layout would show right now. In either
// single-source layout only the selected source can appear; with the overlay
// layout an unavailable source leaves the other visible.
struct SceneVisibility {
  bool screen = false;
  bool camera = false;
  bool any() const noexcept { return screen || camera; }
};

SceneVisibility scene_visibility(const Snapshot& snapshot,
                                 CanvasId canvas = CanvasId::Horizontal) noexcept;

// -------------------------------------------------------------- updates ----

struct SourceChanged { SourceState state; bool operator==(const SourceChanged&) const = default; };
struct SceneChanged { SceneState state; bool operator==(const SceneChanged&) const = default; };
struct RecordingChanged { RecordingState state; bool operator==(const RecordingChanged&) const = default; };
struct StreamChanged { StreamState state; bool operator==(const StreamChanged&) const = default; };

// The whole destination list, in user order.
struct DestinationsChanged {
  std::vector<DestinationState> destinations;
  bool broadcasting = false;
  bool operator==(const DestinationsChanged&) const = default;
};

// Result of ListSources. Not part of the snapshot; query again when needed.
struct SourcesListed {
  SourceSlot slot = SourceSlot::Screen;
  std::vector<SourceDescriptor> sources;
  bool operator==(const SourcesListed&) const = default;
};

// The core refused a command; no state changed. `cause` on the Update names it.
struct CommandRejected { Reason reason; bool operator==(const CommandRejected&) const = default; };

using Event = std::variant<SourceChanged, SceneChanged, RecordingChanged,
                           StreamChanged, SourcesListed, CommandRejected,
                           DestinationsChanged>;

// One ordered notification. Source and output events carry the full new state
// of the affected component, including its session id and reason, so a client
// never needs to infer what changed. `cause` is set when a command produced the
// update synchronously and is empty when an adapter event did.
struct Update {
  std::uint64_t sequence = 0;
  std::optional<CommandId> cause;
  Event event;

  bool operator==(const Update&) const = default;
};

// Folds an update into a client-side copy of the snapshot. Updates must be
// applied in order.
void apply_update(Snapshot& snapshot, const Update& update);

// Replaces every occurrence of `secret` in `text` with "***". No-op when
// `secret` is empty.
std::string redact(std::string text, std::string_view secret);

}  // namespace obsunix
