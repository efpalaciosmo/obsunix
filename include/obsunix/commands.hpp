#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "obsunix/ids.hpp"
#include "obsunix/scene.hpp"
#include "obsunix/types.hpp"

namespace obsunix {

// Ask the capture adapter for selectable sources; answered by SourcesListed.
struct ListSources { SourceSlot slot = SourceSlot::Screen; };

// Open or replace the source in a slot. For the screen slot an unset device id
// shows the desktop picker; camera and microphone require a device id. While a
// source is active the current one keeps running until the new one opens, and
// stays selected if the replacement is canceled or fails.
struct SelectSource {
  SourceSlot slot = SourceSlot::Screen;
  std::optional<std::string> device_id;
};

// Release the slot's source, or cancel a pending open.
struct RemoveSource { SourceSlot slot = SourceSlot::Screen; };

// Applies a layout preset to both canvases of the active scene.
struct SetLayout { Layout layout = Layout::ScreenOnly; };

// Scenes. Allowed while outputs run; a change to the active scene is what the
// outputs show from the next frame. Names must not be empty.
struct CreateScene { std::string name; };  // appended and selected
struct DuplicateScene { SceneId scene; std::string name; };  // placed after, selected
struct RenameScene { SceneId scene; std::string name; };
struct RemoveScene { SceneId scene; };  // the last scene cannot be removed
struct SelectScene { SceneId scene; };
struct UndoSceneEdit {};
struct RedoSceneEdit {};

// Move, resize, show, or hide one video source on one canvas of one scene.
struct SetLayer {
  SceneId scene;
  CanvasId canvas = CanvasId::Horizontal;
  SourceSlot slot = SourceSlot::Screen;
  LayerRect rect;
  bool visible = true;
  std::uint64_t gesture = 0;  // consecutive updates of one drag share a nonzero id
};

// Puts the slot's layer on top of the other on that canvas, or below it.
struct SetLayerOnTop {
  SceneId scene;
  CanvasId canvas = CanvasId::Horizontal;
  SourceSlot slot = SourceSlot::Camera;
  bool on_top = true;
};

// Linear gain in [0, MicSettings::kMaxGain].
struct SetMicGain { float gain = 1.0f; };
struct SetMicMuted { bool muted = false; };
struct SetMicNoiseSuppression { bool enabled = false; };
// Independent gain and mute for the system audio.
struct SetSystemGain { float gain = 1.0f; };
struct SetSystemMuted { bool muted = false; };

// Rejected while a recording is starting, running, or finalizing.
struct SetRecordingLocation { std::filesystem::path location; };

// Streaming destinations. The key is masked in state and redacted from
// messages. Update and Remove are rejected while that destination is busy; the
// others are not affected.
struct AddDestination {
  std::string name;
  std::string endpoint;
  std::string key;
  CanvasId canvas = CanvasId::Horizontal;
};
struct UpdateDestination {
  DestinationId destination;
  std::string name;
  std::string endpoint;
  std::optional<std::string> key;  // unset keeps the stored key
  CanvasId canvas = CanvasId::Horizontal;
};
struct RemoveDestination { DestinationId destination; };

// While broadcasting, enabling starts that destination and disabling stops it.
// Disabling and enabling again retries a failed one.
struct SetDestinationEnabled { DestinationId destination; bool enabled = true; };

// Starts every enabled destination that can start; one that cannot is reported
// Failed with the reason and does not hold back the rest. Rejected when no
// enabled destination can start. StopBroadcast stops all of them.
struct StartBroadcast {};
struct StopBroadcast {};

// How the canvases are encoded. Rejected while a recording or a destination is
// busy, or while the broadcast runs.
struct SetVideoSettings { VideoSettings settings; };

// For a host that keeps keys in a secret store: supplies the saved key of a
// destination that has none. Ignored if it already has one, so a key the user
// typed meanwhile wins.
struct RestoreStreamKey {
  DestinationId destination;
  std::string key;
};

// Text and image overlays of a scene. Content is the text or the image's path,
// at most kMaxOverlayText bytes without control characters; a scene holds at
// most kMaxOverlays. A new one gets default_overlay_box on both canvases.
struct AddOverlay {
  SceneId scene;
  OverlayKind kind = OverlayKind::Text;
  std::string content;
  TextColor color = TextColor::White;
  bool backdrop = true;
};
struct UpdateOverlay {
  SceneId scene;
  OverlayId overlay;
  std::string content;
  TextColor color = TextColor::White;
  bool backdrop = true;
};
// Moves, resizes, shows or hides an overlay on one canvas.
struct SetOverlayBox {
  SceneId scene;
  CanvasId canvas = CanvasId::Horizontal;
  OverlayId overlay;
  LayerRect rect;
  bool visible = true;
  std::uint64_t gesture = 0;  // as for SetLayer
};
struct RemoveOverlay {
  SceneId scene;
  OverlayId overlay;
};

// Output starts require an available video source on their canvas of the active
// scene. A recording also needs a save location; a destination needs an rtmp://
// or rtmps:// endpoint and a key.
struct StartRecording {};
struct StopRecording {};

using Command = std::variant<ListSources, SelectSource, RemoveSource, SetLayout,
                             SetMicGain, SetMicMuted, SetMicNoiseSuppression, SetRecordingLocation,
                             StartRecording, StopRecording, CreateScene,
                             DuplicateScene, RenameScene, RemoveScene, SelectScene,
                             SetLayer, SetLayerOnTop, AddDestination,
                             UpdateDestination, RemoveDestination,
                             SetDestinationEnabled, StartBroadcast, StopBroadcast,
                             SetVideoSettings, RestoreStreamKey, SetSystemGain,
                             SetSystemMuted, AddOverlay, UpdateOverlay, SetOverlayBox,
                             RemoveOverlay, UndoSceneEdit, RedoSceneEdit>;

// Stable name of the command type, safe for logs (carries no arguments, so no
// stream key).
std::string_view command_name(const Command& command) noexcept;

}  // namespace obsunix
