#pragma once

// The studio's presentation model: everything the window shows, as plain data
// derived from a core Snapshot plus the UI's own transient state. Pure (no
// toolkit, no clock reads, no commands), so state-to-screen rules are testable
// without a compositor.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "draw.hpp"
#include "obsunix/state.hpp"

namespace obsunix::ui {

enum class Tone : std::uint8_t { Neutral, Accent, Good, Warn, Bad };

// What a control does. `arg` carries the layout, slot, canvas, scene id,
// destination id, or list index, as noted.
enum class Action : std::uint8_t {
  None,
  // scenes
  SelectScene,   // arg: SceneId
  NewScene,
  DuplicateScene,
  RenameScene,
  RemoveScene,
  ScrollScenes,  // arg: index of a scene to show
  // layers of the canvas being edited
  EditCanvas,   // arg: CanvasId (the switch in the layer panel)
  Canvas,       // arg: CanvasId (the preview: drag, or arrow keys when focused)
  ToggleLayer,  // arg: SourceSlot
  SelectLayer,  // arg: SourceSlot
  SwapLayers,   // arg: SourceSlot (raise it, or lower it if it is on top)
  FillLayer,    // the selected layer
  SetLayout,    // arg: Layout (preset for both canvases of the active scene)
  // sources and audio
  ChooseSource,  // arg: SourceSlot (screen: portal picker; others: device menu)
  RemoveSource,  // arg: SourceSlot (also cancels a pending open)
  PickMenuItem,  // arg: index into the open device menu (== item count: refresh)
  CloseMenu,
  ToggleMute,
  MicGain,  // slider
  // recording
  EditLocation,  // text field
  ToggleRecording,
  ChooseRecordingFolder,
  OpenFolder,
  // video settings
  OpenVideo,
  VideoResolution,  // arg: Resolution
  VideoFrameRate,   // arg: frames per second
  VideoBitrate,     // arg: kbit/s, 0 for automatic
  CloseVideo,
  // destinations and the broadcast
  ToggleDestination,   // arg: DestinationId
  RetryDestination,    // arg: DestinationId
  EditDestination,     // arg: DestinationId
  AddDestination,
  ScrollDestinations,  // arg: index of a destination to show
  ToggleBroadcast,
  // go-live check
  ConfirmGoLive,
  CancelGoLive,
  // scene prompt
  FieldSceneName,
  ConfirmPrompt,
  CancelPrompt,
  // destination editor
  FieldDestinationName,
  FieldEndpoint,
  FieldKey,
  DestinationCanvas,  // arg: CanvasId
  DestinationService,  // arg: index into kStreamServices
  SaveDestination,
  DeleteDestination,
  CancelDestination,
  // other
  DismissNotice,
  KeepOpen,  // close dialog
  StopOutputsAndClose,
};

struct ControlId {
  Action action = Action::None;
  std::int64_t arg = 0;
  bool operator==(const ControlId&) const = default;
};

constexpr ControlId control(Action a, std::int64_t arg = 0) { return {a, arg}; }
constexpr ControlId control(Action a, SourceSlot slot) { return {a, static_cast<std::int64_t>(slot)}; }
constexpr ControlId control(Action a, CanvasId canvas) { return {a, static_cast<std::int64_t>(canvas)}; }
constexpr ControlId control(Action a, Layout layout) { return {a, static_cast<std::int64_t>(layout)}; }
constexpr ControlId control(Action a, SceneId id) { return {a, static_cast<std::int64_t>(id.value)}; }
constexpr ControlId control(Action a, DestinationId id) { return {a, static_cast<std::int64_t>(id.value)}; }

// A control's place in the most recently built frame.
struct Hit {
  ControlId id;
  Rect rect;
};

struct Badge {
  std::string text;
  Tone tone = Tone::Neutral;
};

struct Button {
  std::string label;
  bool enabled = true;
  bool pending = false;  // submitted, waiting for the core (or the core is mid-transition)
  bool active = false;   // the state this button reflects is on
  Tone tone = Tone::Neutral;
};

struct LayoutOption {
  Layout layout = Layout::ScreenOnly;
  std::string label;
  bool selected = false;  // both canvases of the active scene are exactly this preset
  bool pending = false;   // requested, not yet confirmed
};

struct SceneRow {
  SceneId id;
  std::string name;
  bool active = false;   // confirmed by core state
  bool pending = false;  // switch requested
};

struct ScenesView {
  std::vector<SceneRow> rows;
  std::size_t anchor = 0;  // a row that must be on screen when the list is paged
  Button create;
  Button duplicate;
  Button rename;
  Button remove;
};

// One video source on one canvas of the active scene.
struct LayerView {
  SourceSlot slot = SourceSlot::Screen;
  std::string name;
  LayerRect rect;  // the unconfirmed geometry while it is being edited
  bool visible = true;
  bool selected = false;
  bool pending = false;        // geometry or visibility not yet confirmed
  bool source_active = false;  // the capture delivers a picture
  std::string note;            // why it has no picture, for the placeholder
};

struct CanvasView {
  CanvasId id = CanvasId::Horizontal;
  std::string title;
  bool editing = false;
  bool has_video = false;          // a visible layer has an active source
  std::array<LayerView, 2> layers;  // bottom first
  std::vector<Badge> uses;          // outputs that show this canvas right now
  std::string caption;              // what viewers of this canvas see
  std::string empty_title;
  std::string empty_detail;
};

// The layer panel; it lists the canvas being edited, top layer first.
struct LayerRow {
  SourceSlot slot = SourceSlot::Screen;
  std::string name;
  bool selected = false;
  Button toggle;  // shown or hidden
  Button swap;    // raise or lower
  bool raises = false;
};

struct LayerPanelView {
  CanvasId canvas = CanvasId::Horizontal;
  std::array<LayerRow, 2> rows;
  std::string position;  // of the selected layer
  std::string size;
  Button fill;
};

struct SourceRow {
  SourceSlot slot = SourceSlot::Screen;
  std::string title;
  std::string name;  // selected source, or what to do next
  Badge status;
  std::string detail;  // reason, advisory, or progress text
  Tone detail_tone = Tone::Neutral;
  Button choose;
  Button remove;
  bool active = false;
};

struct MicView {
  SourceRow device;
  float gain = 1.0f;
  float gain_max = MicSettings::kMaxGain;
  bool gain_pending = false;
  std::string gain_text;
  bool muted = false;
  Button mute;
  std::optional<float> level;  // 0..1 if the host feeds levels
  bool meter_live = false;     // device is active and not muted
};

struct FieldView {
  std::string label;
  std::string text;         // what to draw (the key field shows only a mask)
  std::string placeholder;  // drawn when text is empty
  std::size_t cursor = 0;   // byte offset into the text that is drawn
  bool enabled = true;
};

// The format both outputs use: a summary in the window, and the dialog.
struct VideoView {
  std::string summary;
  Button change;
};

struct VideoDialogView {
  VideoSettings settings;
  bool locked = false;  // an output is busy: shown, not changeable
  std::string hint;
  Button done;
};

// Services offered in the destination editor; picking one fills the server URL.
// The first is "any other server".
struct StreamService {
  const char* name;
  const char* endpoint;
};
inline constexpr std::array<StreamService, 4> kStreamServices{{
    {"Custom", ""},
    {"YouTube", "rtmps://a.rtmps.youtube.com:443/live2"},
    {"Twitch", "rtmp://ingest.global-contribute.live-video.net/app"},
    {"Facebook", "rtmps://rtmp-api.facebook.com:443/rtmp/"},
}};

struct OutputView {
  std::string title;
  Badge status;
  std::string elapsed;  // empty unless the output is running
  Button action;
  std::string detail;
  Tone detail_tone = Tone::Neutral;
  std::string hint;  // why starting would be refused, shown before pressing
  std::optional<Button> choose_folder;
  Button open_folder;  // recording only; hidden unless offered
  bool show_open_folder = false;
};

struct DestinationRow {
  DestinationId id;
  std::string name;
  Badge status;
  std::string target;   // canvas and server; never the key
  std::string elapsed;  // time live
  std::string detail;   // failure or reconnection reason
  Tone detail_tone = Tone::Neutral;
  Button toggle;  // takes part in the broadcast
  Button edit;
  std::optional<Button> retry;
};

struct BroadcastView {
  Badge status;
  std::vector<DestinationRow> rows;
  std::size_t anchor = 0;
  std::string empty_text;
  Button add;
  Button action;  // start or stop the broadcast
  std::string hint;
};

// A modal question about a scene: a name, or a removal to confirm.
struct PromptView {
  std::string title;
  std::string body;
  std::optional<FieldView> field;
  Button confirm;
  Button cancel;
  bool destructive = false;
};

struct EditorView {
  std::string title;
  FieldView name;
  FieldView endpoint;
  FieldView key;
  CanvasId canvas = CanvasId::Horizontal;
  std::array<std::string, 2> canvas_sizes;  // e.g. "1280\u00d7720"
  std::size_t service = 0;                  // index into kStreamServices
  std::string hint;
  Button save;
  Button cancel;
  std::optional<Button> remove;  // only for an existing destination
};

struct Notice {
  std::string text;
  Tone tone = Tone::Warn;
};

struct MenuItem {
  std::string label;
  bool current = false;
};

struct MenuView {
  SourceSlot slot = SourceSlot::Camera;
  std::string title;
  std::vector<MenuItem> items;
  std::string empty_text;  // shown when there are no devices
  std::string refresh_label;
};

// Shown before a broadcast starts when something looks unintended. The user can
// go on anyway.
struct PreflightView {
  std::string title;
  std::vector<std::string> warnings;
  Button confirm;
  Button cancel;
};

struct DialogView {
  std::string title;
  std::string body;
  Button keep_open;
  Button stop_and_close;
  bool waiting = false;  // outputs are stopping; the app closes when they finish
};

struct StudioView {
  ScenesView scenes;
  std::array<CanvasView, 2> canvases;  // indexed by canvas_index()
  LayerPanelView layers;
  std::array<LayoutOption, 3> layouts;
  SourceRow screen;
  SourceRow camera;
  MicView mic;
  FieldView location;
  VideoView video;
  OutputView recording;
  BroadcastView broadcast;
  Badge session;               // overall status in the bottom bar
  std::string session_detail;  // right side of the bottom bar
  std::optional<Notice> notice;
  // At most one of these is set; it takes all input.
  std::optional<MenuView> menu;
  std::optional<PromptView> prompt;
  std::optional<EditorView> editor;
  std::optional<VideoDialogView> video_dialog;
  std::optional<PreflightView> preflight;
  std::optional<DialogView> dialog;

  bool modal() const { return menu || prompt || editor || video_dialog || preflight || dialog; }
};

// ---- UI-local state the view depends on ------------------------------------

// Commands the UI has submitted whose outcome has not been settled yet.
struct PendingFlags {
  std::optional<Layout> layout;
  std::optional<SceneId> scene;
  bool scene_list = false;  // create, duplicate, rename, or remove
  std::array<bool, 3> layer_toggle{};
  bool layer_order = false;
  bool mute = false;
  bool gain = false;
  std::array<bool, 3> select{};
  std::array<bool, 3> remove{};
  bool recording_start = false;
  bool recording_stop = false;
  std::vector<std::uint64_t> destinations;  // DestinationId values
  bool destination_add = false;
  bool broadcast = false;
};

struct FieldState {
  std::string text;
  std::size_t cursor = 0;  // byte offset
  bool dirty = false;      // edited since last synchronized with core state
};

// A layer as the user is putting it, until the core has it.
struct LayerEdit {
  SceneId scene;
  CanvasId canvas = CanvasId::Horizontal;
  SourceSlot slot = SourceSlot::Screen;
  LayerRect rect;
  bool visible = true;
  bool operator==(const LayerEdit&) const = default;
};

struct ScenePrompt {
  enum class Kind : std::uint8_t { New, Duplicate, Rename, Remove };
  Kind kind = Kind::New;
  SceneId scene;  // the subject of Duplicate, Rename, and Remove
  FieldState name;
};

struct DestinationEditor {
  DestinationId id;  // none: a new destination
  FieldState name;
  FieldState endpoint;
  FieldState key;  // the typed key; never rendered, only its length is
  CanvasId canvas = CanvasId::Horizontal;
};

struct LocalUi {
  PendingFlags pending;
  FieldState location;
  CanvasId canvas = CanvasId::Horizontal;  // being edited
  std::optional<SourceSlot> layer;         // chosen layer; unset: the top visible one
  std::optional<LayerEdit> layer_edit;
  std::size_t scene_anchor = 0;
  std::size_t destination_anchor = 0;
  std::optional<ScenePrompt> prompt;
  std::optional<DestinationEditor> editor;
  std::optional<float> gain_drag;
  std::optional<SourceSlot> menu;
  std::array<std::vector<SourceDescriptor>, 3> devices;
  bool video_dialog = false;
  std::vector<std::string> preflight;  // not empty: the go-live check is open
  bool typed_location = true;  // false: the recording folder is only chosen
  bool keys_saved = false;     // the host keeps stream keys between runs
  bool close_dialog = false;
  bool closing = false;  // outputs are being stopped so the app can exit
  std::optional<Notice> notice;
  std::optional<float> mic_level;
  MediaTime now{};
  std::uint64_t preview_drops = 0;
  bool can_open_folder = false;
  bool can_choose_recording_folder = false;
  bool choosing_recording_folder = false;
};

StudioView build_view(const Snapshot& snapshot, const LocalUi& ui);

// Controls that take keyboard focus, in Tab order, for the view as it stands: a
// dialog, editor, prompt, or menu captures focus, otherwise the workspace.
std::vector<ControlId> focus_order(const StudioView& view);

// The layer keyboard and pointer editing apply to on the canvas being edited.
SourceSlot selected_layer(const Snapshot& snapshot, const LocalUi& ui);

// What a broadcast started now would send that the user may not intend: a
// microphone that is off, muted or silent, or a layer without a picture. Empty
// when there is nothing to say, or when no destination could start at all (the
// core then refuses with its own reason). `mic_silent`: the open microphone has
// delivered no signal for a while.
std::vector<std::string> preflight_warnings(const Snapshot& snapshot, bool mic_silent);

// Names offered when the user leaves the field empty.
std::string default_scene_name(const Snapshot& snapshot, const ScenePrompt& prompt);
std::string default_destination_name(const Snapshot& snapshot);

// The server name (and port) of a URL, safe to leave on screen: the path, the
// query, and any user information are dropped because services put keys there.
std::string public_endpoint(std::string_view endpoint);

// "mm:ss" or "h:mm:ss".
std::string format_elapsed(MediaTime elapsed);
std::string layout_label(Layout layout);
std::string canvas_label(CanvasId canvas);
std::string source_label(SourceSlot slot);

}  // namespace obsunix::ui
