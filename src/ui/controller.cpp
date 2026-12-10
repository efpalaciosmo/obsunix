#include "controller.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "text.hpp"

namespace obsunix::ui {
namespace {

bool is_field(Action a) {
  return a == Action::EditLocation || a == Action::EditEndpoint || a == Action::EditKey;
}
constexpr float kGainStep = 0.05f;

}  // namespace

StudioController::StudioController(SubmitFn submit, const Clock& clock, StudioHooks hooks)
    : submit_(std::move(submit)), clock_(clock), hooks_(std::move(hooks)) {
  ui_.can_open_folder = static_cast<bool>(hooks_.open_folder);
  ui_.can_choose_recording_folder = static_cast<bool>(hooks_.choose_recording_folder);
}

// ---------------------------------------------------------------- state ----

void StudioController::on_snapshot(const Snapshot& snapshot) {
  snapshot_ = snapshot;
  ui_.location = {snapshot.recording.location.string(), snapshot.recording.location.string().size(), false};
  ui_.endpoint = {snapshot.stream.destination.endpoint, snapshot.stream.destination.endpoint.size(), false};
  mark();
}

void StudioController::sync_fields(const Snapshot& next) {
  // A field follows the core when the core's value changes, unless the user is
  // in the middle of editing it.
  const auto loc = next.recording.location.string();
  if (loc != snapshot_.recording.location.string() && !ui_.location.dirty) {
    ui_.location = {loc, loc.size(), false};
  }
  const auto& ep = next.stream.destination.endpoint;
  if (ep != snapshot_.stream.destination.endpoint && !ui_.endpoint.dirty) {
    ui_.endpoint = {ep, ep.size(), false};
  }
}

void StudioController::on_update(const Update& update) {
  Snapshot next = snapshot_;
  apply_update(next, update);
  sync_fields(next);
  snapshot_ = std::move(next);

  if (const auto* listed = std::get_if<SourcesListed>(&update.event)) {
    ui_.devices[slot_index(listed->slot)] = listed->sources;
  } else if (const auto* rejected = std::get_if<CommandRejected>(&update.event)) {
    // Only surface refusals of commands this UI sent.
    if (update.cause && submitted_.contains(update.cause->value)) {
      ui_.notice = Notice{rejected->reason.message, Tone::Warn};
    }
  } else if (std::holds_alternative<SourceChanged>(update.event)) {
    // A device that vanished while its menu was open: keep the menu, the list
    // is refreshed explicitly.
  }
  mark();
}

void StudioController::settle() {
  if (!awaiting_settle_) return;  // nothing was submitted: no redraw needed
  awaiting_settle_ = false;
  submitted_.clear();
  ui_.pending = {};
  if (!dragging_gain_) {
    ui_.gain_drag.reset();
    last_gain_sent_ = -1.0f;
  }
  mark();
}

CommandId StudioController::submit(Command command) {
  const auto id = submit_(std::move(command));
  if (id) submitted_.insert(id.value);
  awaiting_settle_ = true;
  ui_.notice.reset();
  mark();
  return id;
}

LocalUi StudioController::local() const {
  LocalUi copy = ui_;
  copy.now = clock_.now();
  return copy;
}

StudioView StudioController::view() const { return build_view(snapshot_, local()); }

bool StudioController::take_dirty() { return std::exchange(dirty_, false); }

bool StudioController::tick() {
  const auto v = view();
  const std::string elapsed = v.recording.elapsed + "|" + v.stream.elapsed;
  if (elapsed != shown_elapsed_) {
    shown_elapsed_ = elapsed;
    mark();
    return true;
  }
  return false;
}

void StudioController::recording_folder_chosen(std::filesystem::path folder, std::string error) {
  if (!ui_.choosing_recording_folder) return;
  ui_.choosing_recording_folder = false;
  if (!error.empty()) {
    ui_.notice = Notice{std::move(error), Tone::Warn};
  } else if (!folder.empty()) {
    const auto current = snapshot_.recording.location.string();
    ui_.location = {current, current.size(), false};
    submit(SetRecordingLocation{std::move(folder)});
  }
  mark();
}

void StudioController::set_mic_level(std::optional<float> level) {
  if (level) level = std::clamp(*level, 0.0f, 1.0f);
  if (level != ui_.mic_level) {
    ui_.mic_level = level;
    mark();
  }
}

void StudioController::set_preview_drops(std::uint64_t drops) {
  if (drops != ui_.preview_drops) {
    ui_.preview_drops = drops;
    mark();
  }
}

// ---------------------------------------------------------------- close ----

bool StudioController::request_close() {
  if (snapshot_.outputs_idle()) return true;
  ui_.close_dialog = true;
  focus_ = control(Action::KeepOpen);
  mark();
  return false;
}

void StudioController::stop_outputs_for_close() {
  ui_.closing = true;
  ui_.close_dialog = false;
  const auto& r = snapshot_.recording;
  if (r.phase == RecordingPhase::Starting || r.phase == RecordingPhase::Recording) {
    submit(StopRecording{});
  }
  const auto& s = snapshot_.stream;
  if (s.phase == StreamPhase::Connecting || s.phase == StreamPhase::Live) {
    submit(StopStreaming{});
  }
  mark();
}

bool StudioController::close_ready() const { return ui_.closing && snapshot_.outputs_idle(); }

// -------------------------------------------------------------- actions ----

void StudioController::start_recording() {
  if (ui_.pending.recording_start || ui_.choosing_recording_folder) return;
  if (ui_.location.dirty && !ui_.location.text.empty()) {
    submit(SetRecordingLocation{ui_.location.text});
    ui_.location.dirty = false;
  }
  ui_.pending.recording_start = true;
  submit(StartRecording{});
}

void StudioController::start_streaming() {
  if (ui_.pending.stream_start) return;
  if (ui_.endpoint.dirty || ui_.key.dirty) {
    submit(SetDestination{ui_.endpoint.text, ui_.key.text});
    ui_.endpoint.dirty = false;
    ui_.key.dirty = false;
  }
  ui_.pending.stream_start = true;
  submit(StartStreaming{});
}

void StudioController::activate(ControlId id) {
  const auto slot_of = [&] { return static_cast<SourceSlot>(id.arg); };
  switch (id.action) {
    case Action::None: break;
    case Action::SetLayout: {
      const auto layout = static_cast<Layout>(id.arg);
      if (layout == snapshot_.scene.layout || ui_.pending.layout == layout) break;
      ui_.pending.layout = layout;
      submit(SetLayout{layout});
      break;
    }
    case Action::ChooseSource: {
      const auto slot = slot_of();
      if (slot == SourceSlot::Screen) {
        ui_.pending.select[slot_index(slot)] = true;
        submit(SelectSource{slot, std::nullopt});
      } else {
        ui_.menu = slot;
        submit(ListSources{slot});
        focus_ = control(Action::PickMenuItem, 0);
      }
      break;
    }
    case Action::RemoveSource:
      ui_.pending.remove[slot_index(slot_of())] = true;
      submit(RemoveSource{slot_of()});
      break;
    case Action::PickMenuItem: {
      if (!ui_.menu) break;
      const auto slot = *ui_.menu;
      const auto& devices = ui_.devices[slot_index(slot)];
      const auto index = static_cast<std::size_t>(id.arg);
      if (index < devices.size()) {
        ui_.menu.reset();
        ui_.pending.select[slot_index(slot)] = true;
        submit(SelectSource{slot, devices[index].device_id});
        focus_ = control(Action::ChooseSource, static_cast<int>(slot));
      } else {
        submit(ListSources{slot});
      }
      break;
    }
    case Action::CloseMenu:
      if (ui_.menu) focus_ = control(Action::ChooseSource, static_cast<int>(*ui_.menu));
      ui_.menu.reset();
      mark();
      break;
    case Action::ToggleMute:
      if (ui_.pending.mute) break;
      ui_.pending.mute = true;
      submit(SetMicMuted{!snapshot_.scene.mic.muted});
      break;
    case Action::MicGain: break;  // slider: pointer drag and arrow keys
    case Action::EditLocation:
    case Action::EditEndpoint:
    case Action::EditKey: break;  // focus is enough
    case Action::ToggleRecording: {
      const auto phase = snapshot_.recording.phase;
      if (phase == RecordingPhase::Starting || phase == RecordingPhase::Recording) {
        if (ui_.pending.recording_stop) break;
        ui_.pending.recording_stop = true;
        submit(StopRecording{});
      } else if (phase != RecordingPhase::Finalizing) {
        start_recording();
      }
      break;
    }
    case Action::ToggleStreaming: {
      const auto phase = snapshot_.stream.phase;
      if (phase == StreamPhase::Connecting || phase == StreamPhase::Live) {
        if (ui_.pending.stream_stop) break;
        ui_.pending.stream_stop = true;
        submit(StopStreaming{});
      } else if (phase != StreamPhase::Stopping) {
        start_streaming();
      }
      break;
    }
    case Action::ChooseRecordingFolder:
      if (const auto button = view().recording.choose_folder; button && button->enabled) {
        ui_.choosing_recording_folder = true;
        mark();
        hooks_.choose_recording_folder();
      }
      break;
    case Action::OpenFolder:
      if (hooks_.open_folder && snapshot_.recording.saved_path) {
        hooks_.open_folder(snapshot_.recording.saved_path->parent_path());
      }
      break;
    case Action::DismissNotice:
      ui_.notice.reset();
      mark();
      break;
    case Action::KeepOpen:
      ui_.close_dialog = false;
      focus_.reset();
      mark();
      break;
    case Action::StopOutputsAndClose: stop_outputs_for_close(); break;
  }
}

// ------------------------------------------------------------- keyboard ----

FieldState* StudioController::focused_field() {
  if (!focus_) return nullptr;
  switch (focus_->action) {
    case Action::EditLocation: return &ui_.location;
    case Action::EditEndpoint: return &ui_.endpoint;
    case Action::EditKey: return &ui_.key;
    default: return nullptr;
  }
}

bool StudioController::wants_text_input() const {
  if (!focus_ || !is_field(focus_->action)) return false;
  const auto v = view();
  if (v.dialog || v.menu) return false;
  return focus_->action == Action::EditLocation ? v.location.enabled : v.endpoint.enabled;
}

void StudioController::move_focus(int step) {
  const auto order = focus_order(view());
  if (order.empty()) return;
  auto it = focus_ ? std::find(order.begin(), order.end(), *focus_) : order.end();
  std::ptrdiff_t index;
  if (it == order.end()) {
    index = step > 0 ? 0 : static_cast<std::ptrdiff_t>(order.size()) - 1;
  } else {
    index = (it - order.begin() + step + static_cast<std::ptrdiff_t>(order.size())) %
            static_cast<std::ptrdiff_t>(order.size());
  }
  focus_ = order[static_cast<std::size_t>(index)];
  mark();
}

void StudioController::edit_key(const KeyEvent& e, FieldState& f) {
  f.cursor = std::min(f.cursor, f.text.size());
  switch (e.key) {
    case Key::Left: f.cursor = utf8_prev(f.text, f.cursor); break;
    case Key::Right: f.cursor = utf8_next(f.text, f.cursor); break;
    case Key::Home: f.cursor = 0; break;
    case Key::End: f.cursor = f.text.size(); break;
    case Key::Backspace:
      if (f.cursor > 0) {
        const auto prev = utf8_prev(f.text, f.cursor);
        f.text.erase(prev, f.cursor - prev);
        f.cursor = prev;
        f.dirty = true;
      }
      break;
    case Key::Delete:
      if (f.cursor < f.text.size()) {
        f.text.erase(f.cursor, utf8_next(f.text, f.cursor) - f.cursor);
        f.dirty = true;
      }
      break;
    case Key::Enter:
      if (focus_ && focus_->action == Action::EditLocation) {
        if (f.dirty && !f.text.empty()) {
          submit(SetRecordingLocation{f.text});
          f.dirty = false;
        }
      } else if (focus_ && (ui_.endpoint.dirty || ui_.key.dirty)) {
        submit(SetDestination{ui_.endpoint.text, ui_.key.text});
        ui_.endpoint.dirty = ui_.key.dirty = false;
      }
      break;
    default: break;
  }
  mark();
}

void StudioController::step_gain(float delta) {
  const float base = ui_.gain_drag.value_or(snapshot_.scene.mic.gain);
  const float next = std::clamp(base + delta, 0.0f, MicSettings::kMaxGain);
  if (next == base && ui_.gain_drag) return;
  ui_.gain_drag = next;
  ui_.pending.gain = true;
  submit(SetMicGain{next});
}

void StudioController::key_press(const KeyEvent& e) {
  const auto v = view();

  if (v.dialog) {
    if (e.key == Key::Escape) return activate(control(Action::KeepOpen));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (e.key == Key::Left || e.key == Key::Right) return move_focus(e.key == Key::Left ? -1 : 1);
    if ((e.key == Key::Enter || e.key == Key::Space) && focus_) return activate(*focus_);
    return;
  }

  if (v.menu) {
    if (e.key == Key::Escape) return activate(control(Action::CloseMenu));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (e.key == Key::Down) return move_focus(1);
    if (e.key == Key::Up) return move_focus(-1);
    if (e.key == Key::Enter || e.key == Key::Space) {
      activate(focus_.value_or(control(Action::CloseMenu)));
    }
    return;
  }

  if (auto* field = focused_field(); field && wants_text_input()) {
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (e.key == Key::Escape) {
      focus_.reset();
      mark();
      return;
    }
    return edit_key(e, *field);
  }

  switch (e.key) {
    case Key::Tab: return move_focus(e.shift ? -1 : 1);
    case Key::Escape:
      if (ui_.notice) {
        ui_.notice.reset();
        mark();
      } else if (focus_) {
        focus_.reset();
        mark();
      }
      return;
    case Key::Enter:
    case Key::Space:
      if (focus_) activate(*focus_);
      return;
    case Key::Left:
    case Key::Right:
    case Key::Home:
    case Key::End:
      if (focus_ && focus_->action == Action::MicGain) {
        if (e.key == Key::Home) return step_gain(-MicSettings::kMaxGain);
        if (e.key == Key::End) return step_gain(MicSettings::kMaxGain);
        return step_gain(e.key == Key::Left ? -kGainStep : kGainStep);
      }
      // Layout choices behave as one group: arrows move between them.
      if (focus_ && focus_->action == Action::SetLayout &&
          (e.key == Key::Left || e.key == Key::Right)) {
        const int n = 3;
        const int next = (focus_->arg + (e.key == Key::Right ? 1 : n - 1)) % n;
        focus_ = control(Action::SetLayout, next);
        mark();
      }
      return;
    case Key::Up:
    case Key::Down:
      if (focus_ && focus_->action == Action::MicGain) {
        step_gain(e.key == Key::Up ? kGainStep : -kGainStep);
      }
      return;
    default: return;
  }
}

void StudioController::text_input(std::string_view utf8) {
  auto* field = focused_field();
  if (!field || !wants_text_input() || utf8.empty()) return;
  // Single-line fields: drop control characters and line breaks from pastes.
  std::string clean;
  for (std::size_t i = 0; i < utf8.size();) {
    const auto start = i;
    const char32_t cp = utf8_decode(utf8, i);
    if (cp >= 0x20 && cp != 0x7F) clean.append(utf8.substr(start, i - start));
  }
  if (clean.empty()) return;
  field->cursor = std::min(field->cursor, field->text.size());
  field->text.insert(field->cursor, clean);
  field->cursor += clean.size();
  field->dirty = true;
  mark();
}

// -------------------------------------------------------------- pointer ----

std::optional<Rect> StudioController::rect_of(ControlId id) const {
  for (const auto& h : hits_) {
    if (h.id == id) return h.rect;
  }
  return std::nullopt;
}

void StudioController::set_hits(std::vector<Hit> hits) { hits_ = std::move(hits); }

void StudioController::set_gain_from_x(float x, bool final) {
  const auto rect = rect_of(control(Action::MicGain));
  if (!rect || rect->w <= 0) return;
  float gain = std::clamp((x - rect->x) / rect->w, 0.0f, 1.0f) * MicSettings::kMaxGain;
  gain = std::round(gain / 0.01f) * 0.01f;  // whole percent
  ui_.gain_drag = gain;
  if (std::fabs(gain - last_gain_sent_) >= 0.005f || final) {
    if (gain != last_gain_sent_) {
      last_gain_sent_ = gain;
      ui_.pending.gain = true;
      submit(SetMicGain{gain});
    }
  }
  mark();
}

void StudioController::pointer_motion(float x, float y) {
  std::optional<ControlId> over;
  // Later hits are drawn on top (menus, dialogs), so scan from the back.
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    if (it->rect.contains(x, y)) {
      over = it->id;
      break;
    }
  }
  if (over != hover_) {
    hover_ = over;
    mark();
  }
  if (dragging_gain_) set_gain_from_x(x, false);
}

void StudioController::pointer_leave() {
  if (hover_) {
    hover_.reset();
    mark();
  }
}

void StudioController::pointer_press(float x, float y) {
  pointer_motion(x, y);
  pressed_ = hover_;
  if (!pressed_) {
    // A click on empty space closes an open menu and drops focus.
    if (ui_.menu) activate(control(Action::CloseMenu));
    return;
  }
  focus_ = pressed_;
  if (pressed_->action == Action::MicGain) {
    dragging_gain_ = true;
    last_gain_sent_ = -1.0f;
    set_gain_from_x(x, false);
  } else if (is_field(pressed_->action)) {
    // Place the caret at the end of the clicked field.
    if (auto* f = focused_field()) f->cursor = f->text.size();
  }
  mark();
}

void StudioController::pointer_release(float x, float y) {
  pointer_motion(x, y);
  if (dragging_gain_) {
    set_gain_from_x(x, true);
    dragging_gain_ = false;
    awaiting_settle_ = true;  // the drag value is shown until the next settle()
    pressed_.reset();
    return;
  }
  const auto pressed = pressed_;
  pressed_.reset();
  if (pressed && hover_ == pressed && !is_field(pressed->action)) activate(*pressed);
}

}  // namespace obsunix::ui
