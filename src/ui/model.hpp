#pragma once

// The studio's presentation model: everything the window shows, as plain data
// derived from a core Snapshot plus the UI's own transient state. Pure (no
// toolkit, no clock reads, no commands), so state-to-screen rules are testable
// without a compositor.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "draw.hpp"
#include "obsunix/state.hpp"

namespace obsunix::ui {

enum class Tone : std::uint8_t { Neutral, Accent, Good, Warn, Bad };

// What a control does. `arg` carries the layout, slot, or menu index.
enum class Action : std::uint8_t {
  None,
  SetLayout,        // arg: Layout
  ChooseSource,     // arg: SourceSlot (screen: portal picker; others: device menu)
  RemoveSource,     // arg: SourceSlot (also cancels a pending open)
  PickMenuItem,     // arg: index into the open device menu (== item count: refresh)
  CloseMenu,
  ToggleMute,
  MicGain,          // slider
  EditLocation,     // text fields
  EditEndpoint,
  EditKey,
  ToggleRecording,  // start, or stop while starting/recording
  ToggleStreaming,  // go live, or stop while connecting/live
  ChooseRecordingFolder,
  OpenFolder,
  DismissNotice,
  KeepOpen,         // close dialog
  StopOutputsAndClose,
};

struct ControlId {
  Action action = Action::None;
  int arg = 0;
  bool operator==(const ControlId&) const = default;
};

constexpr ControlId control(Action a, int arg = 0) { return {a, arg}; }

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
  bool selected = false;  // confirmed by core state
  bool pending = false;   // requested, not yet confirmed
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

struct PreviewView {
  bool has_video = false;  // the selected layout shows at least one source
  std::string caption;     // what viewers will see
  std::string empty_title;
  std::string empty_detail;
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

struct DialogView {
  std::string title;
  std::string body;
  Button keep_open;
  Button stop_and_close;
  bool waiting = false;  // outputs are stopping; the app closes when they finish
};

struct StudioView {
  PreviewView preview;
  std::array<LayoutOption, 3> layouts;
  SourceRow screen;
  SourceRow camera;
  MicView mic;
  FieldView location;
  FieldView endpoint;
  FieldView key;
  OutputView recording;
  OutputView stream;
  Badge session;                  // overall status in the bottom bar
  std::string session_detail;     // right side of the bottom bar
  std::optional<Notice> notice;
  std::optional<MenuView> menu;
  std::optional<DialogView> dialog;
};

// ---- UI-local state the view depends on ------------------------------------

// Commands the UI has submitted whose outcome has not been settled yet.
struct PendingFlags {
  std::optional<Layout> layout;
  bool mute = false;
  bool gain = false;
  std::array<bool, 3> select{};
  std::array<bool, 3> remove{};
  bool recording_start = false;
  bool recording_stop = false;
  bool stream_start = false;
  bool stream_stop = false;
};

struct FieldState {
  std::string text;
  std::size_t cursor = 0;  // byte offset
  bool dirty = false;      // edited since last synchronized with core state
};

struct LocalUi {
  PendingFlags pending;
  FieldState location;
  FieldState endpoint;
  FieldState key;  // the typed key; never rendered, only its length is
  std::optional<float> gain_drag;
  std::optional<SourceSlot> menu;
  std::array<std::vector<SourceDescriptor>, 3> devices;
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

// Controls that take keyboard focus, in Tab order, for the view as it stands:
// a dialog is modal, an open menu captures focus, otherwise the main workspace.
std::vector<ControlId> focus_order(const StudioView& view);

// "mm:ss" or "h:mm:ss".
std::string format_elapsed(MediaTime elapsed);
std::string layout_label(Layout layout);

}  // namespace obsunix::ui
