#pragma once

// The studio's presentation model: everything the window shows, as plain data
// derived from a core Snapshot plus the UI's own transient state. Pure (no
// toolkit, no clock reads, no commands), so state-to-screen rules are testable
// without a compositor.

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dock.hpp"
#include "draw.hpp"
#include "obsunix/accounts.hpp"
#include "obsunix/state.hpp"

namespace obsunix::ui {

enum class Tone : std::uint8_t { Neutral, Accent, Good, Warn, Bad };

// What a control does. `arg` carries the layout, slot, canvas, scene id,
// destination id, or list index, as noted.
enum class Action : std::uint8_t {
  None,
  Fullscreen,
  Panels,
  TogglePanel,   // arg: panel index
  ResetPanels,
  ResizePanel,   // arg: panel to the left of the divider
  ResizeDock,
  // scenes
  SelectScene,   // arg: SceneId
  UndoScene,
  RedoScene,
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
  // text and image overlays of the active scene
  SelectOverlay,    // arg: OverlayId
  ToggleOverlay,    // arg: OverlayId
  EditOverlay,      // arg: OverlayId
  AddTextOverlay,
  AddImageOverlay,
  ScrollOverlays,   // arg: index of an overlay to show
  // overlay editor
  FieldOverlay,
  OverlayColor,     // arg: TextColor
  OverlayBackdrop,  // arg: 1 with a plate, 0 without
  BrowseImage,
  SaveOverlay,
  DeleteOverlay,
  CancelOverlay,
  // sources and audio
  ChooseSource,  // arg: SourceSlot (screen: portal picker; others: device menu)
  RemoveSource,  // arg: SourceSlot (also cancels a pending open)
  PickMenuItem,  // arg: index into the open device menu (== item count: refresh)
  CloseMenu,
  ToggleMicDenoise,
  ToggleMute,
  MicGain,  // slider
  ToggleSystemMute,
  SystemGain,  // slider
  // recording
  EditLocation,  // text field
  ToggleRecording,
  RecoverRecording,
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
  // chat and platform accounts
  BroadcastTab,    // arg: 0 destinations, 1 chat
  ToggleChat,      // arg: Platform
  OpenAccounts,
  AccountsPlatform,  // arg: Platform
  FieldClientId,
  FieldClientSecret,
  FieldStreamTitle,
  FieldStreamDescription,
  FieldStreamCategory,
  SignIn,
  CancelSignIn,
  SignOut,
  OpenVerification,
  UpdateStreamInfo,
  CloseAccounts,
  ChooseVisibility,      // arg: Visibility
  AddAccountDestination,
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
constexpr ControlId control(Action a, OverlayId id) { return {a, static_cast<std::int64_t>(id.value)}; }
constexpr ControlId control(Action a, Platform p) { return {a, static_cast<std::int64_t>(p)}; }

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
  Button undo;
  Button redo;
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

// One overlay on one canvas.
struct OverlayView {
  OverlayId id;
  std::string name;
  LayerRect rect;  // the unconfirmed geometry while it is being edited
  bool visible = true;
  bool selected = false;
  bool pending = false;
};

struct CanvasView {
  CanvasId id = CanvasId::Horizontal;
  std::string title;
  bool editing = false;
  bool has_video = false;          // a visible layer has an active source
  std::array<LayerView, 2> layers;  // bottom first
  std::vector<OverlayView> overlays;  // above the layers, bottom first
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

// The overlays of the active scene, top first; toggles act on the canvas being
// edited.
struct OverlayRow {
  OverlayId id;
  std::string name;
  bool selected = false;
  Button toggle;
  Button edit;
};

struct OverlayPanelView {
  std::vector<OverlayRow> rows;
  std::size_t anchor = 0;
  std::string empty_text;
  Button add_text;
  Button add_image;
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

// A device with a volume: the microphone or the system audio.
struct AudioStripView {
  SourceRow device;
  float gain = 1.0f;
  float gain_max = MicSettings::kMaxGain;
  bool gain_pending = false;
  std::string gain_text;
  bool muted = false;
  Button mute;
  Button denoise;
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

// The destination the studio keeps for a signed-in YouTube account. It is known
// by this name: renamed, it is an ordinary destination.
inline constexpr const char* kYouTubeDestination = "YouTube account";
const DestinationState* youtube_destination(const Snapshot& snapshot);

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
  std::optional<Button> recover;
  Button open_folder;  // recording only; hidden unless offered
  bool show_open_folder = false;
};

enum class ServiceIcon { Custom, YouTube, Twitch, Facebook, TikTok, Kick, Instagram };

struct DestinationRow {
  ServiceIcon service = ServiceIcon::Custom;
  DestinationId id;
  std::string name;
  Badge status;
  CanvasId canvas = CanvasId::Horizontal;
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

struct ChatLine {
  Platform platform = Platform::Twitch;
  std::string author;
  std::string text;
  bool highlighted = false;
};

struct ChatAccountRow {
  Platform platform = Platform::Twitch;
  std::string note;
  Tone tone = Tone::Neutral;
  Button toggle;  // read this chat
};

// The second face of the broadcast card, present when the host has accounts.
struct ChatView {
  bool open = false;  // shown instead of the destinations
  std::array<ChatAccountRow, 2> accounts;
  std::vector<ChatLine> lines;  // oldest first
  std::string empty_text;
  Button manage;
};

// Signing in, and then the stream's title.
struct AccountsView {
  Platform platform = Platform::Twitch;
  SignInState state = SignInState::SignedOut;
  std::string status;
  Tone status_tone = Tone::Neutral;
  std::optional<FieldView> client_id;      // signed out
  std::optional<FieldView> client_secret;  // signed out, YouTube
  std::string code;                        // waiting for the user
  std::string url;
  std::optional<FieldView> title;     // signed in
  std::optional<FieldView> category;  // signed in, Twitch
  std::optional<Visibility> visibility;  // signed in, YouTube
  std::optional<Button> add_destination;  // signed in, YouTube without one
  std::string hint;
  Tone hint_tone = Tone::Neutral;
  std::optional<Button> primary;  // sign in, open the page, or update
  Action primary_action = Action::None;
  std::optional<Button> secondary;  // cancel signing in, or sign out
  Action secondary_action = Action::None;
  Button close;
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

struct OverlayEditorView {
  std::string title;
  OverlayKind kind = OverlayKind::Text;
  FieldView content;
  TextColor color = TextColor::White;
  bool backdrop = true;
  std::optional<Button> browse;  // images, when the host can ask for a file
  std::string hint;
  Button save;
  Button cancel;
  std::optional<Button> remove;  // only for an existing overlay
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

struct YouTubeReviewView {
  FieldView title, description;
  Visibility visibility;
  std::string error;
};

// YouTube settings and any existing warnings share one confirmation.
struct PreflightView {
  std::optional<YouTubeReviewView> youtube;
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

struct Workspace {
  Dock dock;
  bool panels_open = false;
  bool fullscreen = false;
  std::optional<SourceSlot> dragging_source;
  bool can_drop = false;
};

struct StudioView {
  Workspace workspace;
  ScenesView scenes;
  std::array<CanvasView, 2> canvases;  // indexed by canvas_index()
  LayerPanelView layers;
  OverlayPanelView overlays;
  std::array<LayoutOption, 3> layouts;
  SourceRow screen;
  SourceRow camera;
  AudioStripView mic;
  AudioStripView system_audio;
  FieldView location;
  VideoView video;
  OutputView recording;
  BroadcastView broadcast;
  std::optional<ChatView> chat;
  Badge session;               // overall status in the bottom bar
  std::string session_detail;
  std::string usage;           // CPU, GPU and bitrate, at its far end
  std::optional<Notice> notice;
  // At most one of these is set; it takes all input.
  std::optional<MenuView> menu;
  std::optional<PromptView> prompt;
  std::optional<EditorView> editor;
  std::optional<OverlayEditorView> overlay_editor;
  std::optional<VideoDialogView> video_dialog;
  std::optional<AccountsView> accounts_dialog;
  std::optional<PreflightView> preflight;
  std::optional<DialogView> dialog;

  bool modal() const {
    return workspace.panels_open || menu || prompt || editor || overlay_editor || video_dialog || accounts_dialog ||
           preflight || dialog;
  }
};

// ---- UI-local state the view depends on ------------------------------------

// Commands the UI has submitted whose outcome has not been settled yet.
struct PendingFlags {
  std::optional<Layout> layout;
  std::optional<SceneId> scene;
  bool scene_list = false;  // create, duplicate, rename, or remove
  std::array<bool, kSlotCount> layer_toggle{};
  bool layer_order = false;
  bool mute = false;
  bool denoise = false;
  bool system_mute = false;
  bool gain = false;  // of LocalUi::gain_slot
  std::array<bool, kSlotCount> select{};
  std::array<bool, kSlotCount> remove{};
  bool recording_start = false;
  bool recording_stop = false;
  std::vector<std::uint64_t> destinations;  // DestinationId values
  bool destination_add = false;
  bool broadcast = false;
  bool overlay_list = false;  // add, change, or remove
  OverlayId overlay_toggle;
};

struct FieldState {
  std::string text;
  std::size_t cursor = 0;  // byte offset
  bool dirty = false;      // edited since last synchronized with core state
};

// A layer or an overlay as the user is putting it, until the core has it.
struct LayerEdit {
  SceneId scene;
  CanvasId canvas = CanvasId::Horizontal;
  SourceSlot slot = SourceSlot::Screen;
  LayerRect rect;
  bool visible = true;
  OverlayId overlay;  // set: an overlay, and `slot` is unused
  std::uint64_t gesture = 0;
  // The same thing on the same canvas, wherever it is put.
  bool same_subject(const LayerEdit& o) const {
    return scene == o.scene && canvas == o.canvas && overlay == o.overlay &&
           (overlay || slot == o.slot);
  }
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

struct OverlayEditor {
  SceneId scene;
  OverlayId id;  // none: a new overlay
  OverlayKind kind = OverlayKind::Text;
  FieldState content;
  TextColor color = TextColor::White;
  bool backdrop = true;
  std::string error;  // why it could not be saved
};

struct YouTubeReview {
  FieldState title, description;
  Visibility visibility;

  YouTubeBroadcast details() const { return {title.text, description.text, visibility}; }
};

struct AccountsDialog {
  Platform platform = Platform::Twitch;
  FieldState client_id;
  FieldState client_secret;  // typed only; never rendered
  FieldState title;
  FieldState category;
};

// What running costs right now. Unset: not measured, or nothing to measure.
struct UsageStats {
  std::optional<int> cpu_percent;  // of all processors
  std::optional<int> gpu_percent;  // the busiest engine this process uses
  std::array<std::optional<std::uint32_t>, 2> kbps;  // encoded, by canvas_index()
  bool mic_filter_failed = false;
  bool operator==(const UsageStats&) const = default;
};

struct LocalUi {
  Workspace workspace;
  PendingFlags pending;
  FieldState location;
  CanvasId canvas = CanvasId::Horizontal;  // being edited
  std::optional<SourceSlot> layer;         // chosen layer; unset: the top visible one
  std::optional<LayerEdit> layer_edit;
  std::size_t scene_anchor = 0;
  std::size_t destination_anchor = 0;
  std::optional<ScenePrompt> prompt;
  std::optional<DestinationEditor> editor;
  std::optional<OverlayEditor> overlay_editor;
  std::optional<OverlayId> overlay;  // chosen overlay; unset: a layer is chosen
  std::size_t overlay_anchor = 0;
  bool can_choose_image = false;
  bool choosing_image = false;
  std::shared_ptr<const AccountsSnapshot> accounts;  // null: the host has none
  bool chat_tab = false;
  std::optional<AccountsDialog> accounts_dialog;
  bool preparing_live = false;  // a YouTube broadcast is being set up
  bool can_open_uri = false;
  std::optional<float> gain_drag;
  SourceSlot gain_slot = SourceSlot::Microphone;  // whose volume is being set
  std::optional<SourceSlot> menu;
  std::array<std::vector<SourceDescriptor>, kSlotCount> devices;
  bool video_dialog = false;
  std::vector<std::string> preflight;  // warnings before going live
  std::optional<YouTubeReview> youtube_review;
  bool typed_location = true;  // false: the recording folder is only chosen
  bool keys_saved = false;     // the host keeps stream keys between runs
  bool close_dialog = false;
  bool closing = false;  // outputs are being stopped so the app can exit
  std::optional<Notice> notice;
  std::optional<float> mic_level;
  std::optional<float> system_level;
  MediaTime now{};
  std::uint64_t preview_drops = 0;
  UsageStats usage;
  bool can_open_folder = false;
  bool can_choose_recording_folder = false;
  bool choosing_recording_folder = false;
  bool can_recover = false;
  bool recovering = false;
  SessionId low_space_session;
  std::filesystem::path recovered_path;
  std::string recovery_error;
};

StudioView build_view(const Snapshot& snapshot, const LocalUi& ui);

// Controls that take keyboard focus, in Tab order, for the view as it stands: a
// dialog, editor, prompt, or menu captures focus, otherwise the workspace.
std::vector<ControlId> focus_order(const StudioView& view);

// The layer keyboard and pointer editing apply to on the canvas being edited.
SourceSlot selected_layer(const Snapshot& snapshot, const LocalUi& ui);

// The chosen overlay of the active scene, if the choice is an overlay.
std::optional<OverlayId> selected_overlay(const Snapshot& snapshot, const LocalUi& ui);

// How an overlay is called in lists: its text, or its image's file name.
std::string overlay_name(const Overlay& overlay);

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
