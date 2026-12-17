#pragma once

// Turns user input into core commands and core updates into a view. It is the
// only place the studio talks to the core, and it has no toolkit dependency:
// the Wayland shell (or a test) feeds it key, text, and pointer events plus the
// hit regions of the last frame it drew.
//
// Pending vs confirmed. The controller never changes what it shows ahead of
// the core, with two exceptions that follow the hand: the gain slider and a
// layer being moved or resized show the value being set, marked as pending.
// Any other command it submits is "pending" until the core has processed it:
// the view marks the control, and the confirmed value stays on screen until an
// update arrives. The core emits nothing for a command that changes nothing,
// so call settle() after every Core::pump(); it ends the pending period for
// everything submitted before that pump.
//
// Layer edits are rate limited by that same call: at most one SetLayer per
// pump, however many pointer events arrive, and settle() submits the newest
// geometry that is still unsent.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "layers.hpp"
#include "model.hpp"
#include "obsunix/commands.hpp"
#include "obsunix/core.hpp"

namespace obsunix::ui {

enum class Key : std::uint8_t {
  Other, Tab, Enter, Space, Escape, Left, Right, Up, Down, Home, End, Backspace, Delete,
  Z, Y, F11,
};

struct KeyEvent {
  Key key = Key::Other;
  bool shift = false;
  bool ctrl = false;
  bool alt = false;
};

// What the pointer should look like where it is.
enum class CursorShape : std::uint8_t {
  Default, Pointer, Text, Move, ResizeWidth, ResizeHeight, ResizeTopLeft, ResizeTopRight, ResizeBottomLeft, ResizeBottomRight,
};

struct StudioHooks {
  // Reveals a saved recording's folder. Unset hides the "Open folder" button;
  // the desktop integration (portal OpenURI in a sandbox) belongs to the host.
  std::function<void(const std::filesystem::path& folder)> open_folder;
  std::function<void()> choose_recording_folder;
  std::function<void(const std::filesystem::path& folder)> recover_recording;
  std::function<SessionId()> low_space_session;
  // Polled once a second by tick().
  std::function<UsageStats()> usage;
  // Asks for an image file; the answer arrives through image_chosen().
  std::function<void()> choose_image;
  // Takes an image chosen for an overlay and returns the path to keep, which is
  // normally a private copy. Empty: not a usable PNG or JPEG. Unset: the path
  // is used as it is.
  std::function<std::filesystem::path(const std::filesystem::path& file)> import_image;
  // Platform sign-in, stream title and chat. Null: the studio shows none of it.
  // Must outlive the controller.
  Accounts* accounts = nullptr;
  // Shows a web page in the user's browser.
  std::function<void(const std::string& url)> open_uri;
  // false: the recording folder is chosen, not typed (a sandboxed build).
  bool typed_location = true;
  // The host keeps stream keys between runs; the editor says so.
  bool keys_saved = false;
};

class StudioController final : public StateObserver {
 public:
  using SubmitFn = std::function<CommandId(Command)>;

  StudioController(SubmitFn submit, const Clock& clock, StudioHooks hooks = {});

  // StateObserver (called on the core thread by Core::pump()).
  void on_snapshot(const Snapshot& snapshot) override;
  void on_update(const Update& update) override;

  // Ends the pending period for commands submitted before the pump that just
  // returned. Call it on the thread that pumps. It may submit a layer edit that
  // was waiting for that pump.
  void settle();

  // ---- input ----
  void set_hits(std::vector<Hit> hits, Size window);  // from the frame just drawn
  void key_press(const KeyEvent& event);
  void text_input(std::string_view utf8);  // typed or pasted text
  void pointer_motion(float x, float y);
  void pointer_press(float x, float y);
  void pointer_release(float x, float y);
  void pointer_leave();

  // ---- host feeds ----
  // A microphone whose level stays at or under kSilentLevel this long counts as
  // silent in the go-live check.
  static constexpr float kSilentLevel = 0.02f;  // about -59 dBFS
  static constexpr MediaTime kSilentAfter = std::chrono::seconds(3);
  // Completes a chooser request on the studio thread. Empty path means canceled.
  void recording_folder_chosen(std::filesystem::path folder, std::string error = {});
  void recovery_finished(std::filesystem::path saved, std::string error = {});
  // Completes choose_image on the studio thread. Empty path means canceled.
  void image_chosen(std::filesystem::path file, std::string error = {});
  // Takes in what the accounts have to say. Call it when they wake the host.
  // Returns true if the view changed.
  bool poll_accounts();
  void set_mic_level(std::optional<float> level);
  void set_system_level(std::optional<float> level);
  void set_preview_drops(std::uint64_t drops);
  // Advances time-driven text (elapsed counters). Returns true if the view changed.
  bool tick();

  // ---- closing ----
  // True when the window may close now. Otherwise a dialog offers to keep the
  // studio open or to stop the outputs and close once they have finished.
  bool request_close();
  // The process was asked to end (a signal): there is nobody to ask, so stop the
  // outputs and close once they have finished. True when it may close now.
  bool shut_down();
  // True once the user chose to stop outputs and they have all finished.
  bool close_ready() const;

  // ---- output ----
  const Snapshot& snapshot() const { return snapshot_; }
  StudioView view() const;
  std::optional<ControlId> focus() const { return focus_; }
  std::optional<ControlId> hover() const { return hover_; }
  CursorShape cursor() const;
  bool fullscreen() const { return ui_.workspace.fullscreen; }
  void leave_fullscreen();
  bool take_dirty();
  bool wants_text_input() const;
  const std::vector<Hit>& hits() const { return hits_; }

 private:
  struct Drag {
    SceneId scene;
    CanvasId canvas = CanvasId::Horizontal;
    SourceSlot slot = SourceSlot::Screen;
    OverlayId overlay;  // set: dragging an overlay, and `slot` is unused
    Handle handle = Handle::Move;
    float x = 0, y = 0;  // where it started
    LayerRect origin;
    Rect area;  // the canvas on screen
    bool moved = false;
  };

  CommandId submit(Command command);
  void activate(ControlId id);
  // Activates the focused control if it is still available.
  void activate_focus();
  void move_focus(int step);
  // Moves focus among the controls of one kind (rows of a list, a segment group).
  void move_within(Action action, int step);
  void set_focus(std::optional<ControlId> id);
  void edit_key(const KeyEvent& event, FieldState& field);
  FieldState* focused_field();
  void sync_fields(const Snapshot& next);
  void follow_lists(const Snapshot& next);
  // The volume of the microphone or the system audio (`slot`).
  float gain_of(SourceSlot slot) const;
  void send_gain(SourceSlot slot, float gain);
  void set_gain_from_x(float x, bool final);
  void step_gain(SourceSlot slot, float delta);
  void start_recording();
  void start_broadcast();
  bool mic_silent() const;
  void stop_outputs_for_close();

  // ---- scenes and layers ----
  void open_prompt(ScenePrompt::Kind kind, SceneId scene);
  void confirm_prompt();
  void set_canvas(CanvasId canvas);
  // Layers of a canvas of the active scene as shown, bottom first.
  std::optional<std::array<Layer, 2>> shown_layers(CanvasId canvas) const;
  // The layer of the active scene including what has not been confirmed yet.
  std::optional<LayerEdit> current_layer(CanvasId canvas, SourceSlot slot) const;
  // The same for an overlay, and for whatever is chosen on the edited canvas.
  std::optional<LayerEdit> current_overlay(CanvasId canvas, OverlayId overlay) const;
  std::optional<LayerEdit> current_selection() const;
  void select(const LayerEdit& subject);

  struct Grab {
    SourceSlot slot = SourceSlot::Screen;
    OverlayId overlay;
    Handle handle = Handle::Move;
  };
  // What a press at (x, y) on a canvas drawn at `area` would take hold of.
  std::optional<Grab> grab_at(CanvasId canvas, const Rect& area, float x, float y) const;

  // ---- accounts ----
  void open_accounts(Platform platform);
  void sync_accounts_dialog();
  void accounts_action(ControlId id);
  bool youtube_signed_in() const;
  // Gets the stream key and adds the destination for it.
  void request_youtube_destination();
  // True if turning this destination on needs a YouTube broadcast first.
  bool needs_youtube(const DestinationState& destination) const;
  // Hold the commands until the user confirms and YouTube is ready.
  void review_youtube(std::vector<Command> then);
  void confirm_youtube();
  void cancel_youtube_setup();
  // Acts on what YouTube answered.
  void follow_youtube();

  // ---- overlays ----
  void open_overlay_editor(OverlayId id, OverlayKind kind);
  void save_overlay();

  void edit_layer(const LayerEdit& edit);
  void flush_layer();
  void nudge_layer(const KeyEvent& event);
  void drag_to(float x, float y);
  void cancel_drag();

  // ---- destinations ----
  void open_editor(DestinationId id);
  void save_destination();

  void close_modal(ControlId back_to);
  LocalUi local() const;
  std::optional<Rect> rect_of(ControlId id) const;
  void mark() { dirty_ = true; }
  void resize_panel(ControlId id, const Dock& origin, float delta);
  void cancel_panel_drag();
  void update_source_drag(float x, float y);

  SubmitFn submit_;
  const Clock& clock_;
  StudioHooks hooks_;

  Snapshot snapshot_;
  LocalUi ui_;
  std::unordered_set<std::uint64_t> submitted_;  // commands awaiting settle()
  std::vector<Hit> hits_;
  std::optional<ControlId> focus_;
  std::optional<ControlId> hover_;
  std::optional<ControlId> pressed_;
  std::optional<Drag> drag_;
  std::uint64_t gesture_ = 0;
  std::optional<LayerEdit> sent_layer_;
  bool layer_in_flight_ = false;  // a SetLayer was submitted since the last settle()
  Size window_;
  float press_x_ = 0, press_y_ = 0;
  std::optional<Dock> dock_origin_;
  float pointer_x_ = 0, pointer_y_ = 0;
  bool dragging_gain_ = false;
  float last_gain_sent_ = -1.0f;
  bool dirty_ = true;
  bool awaiting_settle_ = false;  // something was submitted since the last settle()
  std::string shown_elapsed_;
  std::optional<MediaTime> mic_quiet_since_;  // open and without signal since then
  bool add_after_sign_in_ = false;  // the user is signing in to YouTube here
  bool awaiting_ingest_ = false;    // for a destination to add
  std::vector<Command> after_live_;  // waiting for the YouTube broadcast
};

}  // namespace obsunix::ui
