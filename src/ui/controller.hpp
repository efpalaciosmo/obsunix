#pragma once

// Turns user input into core commands and core updates into a view. It is the
// only place the studio talks to the core, and it has no toolkit dependency:
// the Wayland shell (or a test) feeds it key, text, and pointer events plus the
// hit regions of the last frame it drew.
//
// Pending vs confirmed. The controller never changes what it shows ahead of
// the core. A command it submits is "pending" until the core has processed it:
// the view marks the control, and the confirmed value stays on screen until an
// update arrives. The core emits nothing for a command that changes nothing,
// so call settle() after every Core::pump(); it ends the pending period for
// everything submitted before that pump.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "model.hpp"
#include "obsunix/commands.hpp"
#include "obsunix/core.hpp"

namespace obsunix::ui {

enum class Key : std::uint8_t {
  Other, Tab, Enter, Space, Escape, Left, Right, Up, Down, Home, End, Backspace, Delete,
};

struct KeyEvent {
  Key key = Key::Other;
  bool shift = false;
  bool ctrl = false;
  bool alt = false;
};

struct StudioHooks {
  // Reveals a saved recording's folder. Unset hides the "Open folder" button;
  // the desktop integration (portal OpenURI in a sandbox) belongs to the host.
  std::function<void(const std::filesystem::path& folder)> open_folder;
  std::function<void()> choose_recording_folder;
};

class StudioController final : public StateObserver {
 public:
  using SubmitFn = std::function<CommandId(Command)>;

  StudioController(SubmitFn submit, const Clock& clock, StudioHooks hooks = {});

  // StateObserver (called on the core thread by Core::pump()).
  void on_snapshot(const Snapshot& snapshot) override;
  void on_update(const Update& update) override;

  // Ends the pending period for commands submitted before the pump that just
  // returned. Call it on the thread that pumps.
  void settle();

  // ---- input ----
  void set_hits(std::vector<Hit> hits);  // from the frame just drawn
  void key_press(const KeyEvent& event);
  void text_input(std::string_view utf8);  // typed or pasted text
  void pointer_motion(float x, float y);
  void pointer_press(float x, float y);
  void pointer_release(float x, float y);
  void pointer_leave();

  // ---- host feeds ----
  // Completes a chooser request on the studio thread. Empty path means canceled.
  void recording_folder_chosen(std::filesystem::path folder, std::string error = {});
  void set_mic_level(std::optional<float> level);
  void set_preview_drops(std::uint64_t drops);
  // Advances time-driven text (elapsed counters). Returns true if the view changed.
  bool tick();

  // ---- closing ----
  // True when the window may close now. Otherwise a dialog offers to keep the
  // studio open or to stop the outputs and close once they have finished.
  bool request_close();
  // True once the user chose to stop outputs and they have all finished.
  bool close_ready() const;

  // ---- output ----
  const Snapshot& snapshot() const { return snapshot_; }
  StudioView view() const;
  std::optional<ControlId> focus() const { return focus_; }
  std::optional<ControlId> hover() const { return hover_; }
  bool take_dirty();
  bool wants_text_input() const;
  const std::vector<Hit>& hits() const { return hits_; }

 private:
  CommandId submit(Command command);
  void activate(ControlId id);
  void move_focus(int step);
  void edit_key(const KeyEvent& event, FieldState& field);
  FieldState* focused_field();
  void sync_fields(const Snapshot& next);
  void set_gain_from_x(float x, bool final);
  void step_gain(float delta);
  void start_recording();
  void start_streaming();
  void stop_outputs_for_close();
  LocalUi local() const;
  std::optional<Rect> rect_of(ControlId id) const;
  void mark() { dirty_ = true; }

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
  bool dragging_gain_ = false;
  float last_gain_sent_ = -1.0f;
  bool dirty_ = true;
  bool awaiting_settle_ = false;  // something was submitted since the last settle()
  std::string shown_elapsed_;
};

}  // namespace obsunix::ui
