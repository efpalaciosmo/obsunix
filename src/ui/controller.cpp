#include "controller.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "text.hpp"

namespace obsunix::ui {
namespace {

bool is_field(Action a) {
  return a == Action::EditLocation || a == Action::FieldSceneName ||
         a == Action::FieldDestinationName || a == Action::FieldEndpoint || a == Action::FieldKey;
}
constexpr float kGainStep = 0.05f;
constexpr float kNudge = 0.01f;      // of the canvas, per arrow press
constexpr float kBigNudge = 0.05f;   // with Ctrl

std::string trimmed(std::string_view s) {
  const auto first = s.find_first_not_of(' ');
  if (first == std::string_view::npos) return {};
  const auto last = s.find_last_not_of(' ');
  return std::string(s.substr(first, last - first + 1));
}

FieldState filled(std::string text) {
  const auto size = text.size();
  return {std::move(text), size, false};
}

}  // namespace

StudioController::StudioController(SubmitFn submit, const Clock& clock, StudioHooks hooks)
    : submit_(std::move(submit)), clock_(clock), hooks_(std::move(hooks)) {
  ui_.can_open_folder = static_cast<bool>(hooks_.open_folder);
  ui_.can_choose_recording_folder = static_cast<bool>(hooks_.choose_recording_folder);
  ui_.typed_location = hooks_.typed_location;
  ui_.keys_saved = hooks_.keys_saved;
}

// ---------------------------------------------------------------- state ----

void StudioController::on_snapshot(const Snapshot& snapshot) {
  snapshot_ = snapshot;
  ui_.location = filled(snapshot.recording.location.string());
  for (std::size_t i = 0; i < snapshot.scene.scenes.size(); ++i) {
    if (snapshot.scene.scenes[i].id == snapshot.scene.active) ui_.scene_anchor = i;
  }
  mark();
}

void StudioController::sync_fields(const Snapshot& next) {
  // The field follows the core when the core's value changes, unless the user
  // is in the middle of editing it.
  const auto loc = next.recording.location.string();
  if (loc != snapshot_.recording.location.string() && !ui_.location.dirty) {
    ui_.location = filled(loc);
  }
}

// Keeps paged lists on what just changed, and drops local state whose subject
// is gone.
void StudioController::follow_lists(const Snapshot& next) {
  const bool switched = next.scene.active != snapshot_.scene.active;
  if (switched || next.scene.scenes.size() != snapshot_.scene.scenes.size()) {
    for (std::size_t i = 0; i < next.scene.scenes.size(); ++i) {
      if (next.scene.scenes[i].id == next.scene.active) ui_.scene_anchor = i;
    }
  }
  if (switched) cancel_drag();
  if (next.destinations.size() > snapshot_.destinations.size()) {
    ui_.destination_anchor = next.destinations.size() - 1;
  }
  if (ui_.layer_edit && !next.scene.find(ui_.layer_edit->scene)) {
    ui_.layer_edit.reset();
    sent_layer_.reset();
  }
  if (next.source(SourceSlot::Microphone).session != snapshot_.source(SourceSlot::Microphone).session) {
    mic_quiet_since_.reset();  // another device: listen to it afresh
  }
  if (ui_.prompt && ui_.prompt->scene && !next.scene.find(ui_.prompt->scene)) ui_.prompt.reset();
  if (ui_.editor && ui_.editor->id && !next.destination(ui_.editor->id)) ui_.editor.reset();
}

void StudioController::on_update(const Update& update) {
  Snapshot next = snapshot_;
  apply_update(next, update);
  sync_fields(next);
  follow_lists(next);
  snapshot_ = std::move(next);

  if (const auto* listed = std::get_if<SourcesListed>(&update.event)) {
    ui_.devices[slot_index(listed->slot)] = listed->sources;
  } else if (const auto* rejected = std::get_if<CommandRejected>(&update.event)) {
    // Only surface refusals of commands this UI sent.
    if (update.cause && submitted_.contains(update.cause->value)) {
      ui_.notice = Notice{rejected->reason.message, Tone::Warn};
    }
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
  layer_in_flight_ = false;
  if (ui_.layer_edit) {
    if (sent_layer_ != ui_.layer_edit) {
      flush_layer();
    } else if (!drag_) {
      ui_.layer_edit.reset();
      sent_layer_.reset();
    }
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
  std::string elapsed = v.recording.elapsed;
  for (const auto& row : v.broadcast.rows) elapsed += "|" + row.elapsed;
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
    ui_.location = filled(snapshot_.recording.location.string());
    submit(SetRecordingLocation{std::move(folder)});
  }
  mark();
}

void StudioController::set_mic_level(std::optional<float> level) {
  if (level) level = std::clamp(*level, 0.0f, 1.0f);
  if (!level || *level > kSilentLevel) {
    mic_quiet_since_.reset();
  } else if (!mic_quiet_since_) {
    mic_quiet_since_ = clock_.now();
  }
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
  cancel_drag();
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
  if (snapshot_.broadcasting) submit(StopBroadcast{});
  mark();
}

bool StudioController::shut_down() {
  if (snapshot_.outputs_idle()) return true;
  cancel_drag();
  stop_outputs_for_close();
  focus_ = control(Action::KeepOpen);
  return false;
}

bool StudioController::close_ready() const { return ui_.closing && snapshot_.outputs_idle(); }

// -------------------------------------------------------------- scenes ----

void StudioController::open_prompt(ScenePrompt::Kind kind, SceneId scene) {
  const Scene* subject = snapshot_.scene.find(scene);
  if (kind != ScenePrompt::Kind::New && !subject) return;
  if (kind == ScenePrompt::Kind::Remove && snapshot_.scene.scenes.size() < 2) return;
  cancel_drag();
  ScenePrompt prompt;
  prompt.kind = kind;
  prompt.scene = kind == ScenePrompt::Kind::New ? SceneId{} : scene;
  if (kind == ScenePrompt::Kind::Rename) prompt.name = filled(subject->name);
  ui_.prompt = std::move(prompt);
  focus_ = control(kind == ScenePrompt::Kind::Remove ? Action::CancelPrompt : Action::FieldSceneName);
  mark();
}

void StudioController::close_modal(ControlId back_to) {
  ui_.prompt.reset();
  ui_.editor.reset();
  ui_.video_dialog = false;
  focus_ = back_to;
  mark();
}

void StudioController::confirm_prompt() {
  if (!ui_.prompt) return;
  const ScenePrompt prompt = *ui_.prompt;
  std::string name = trimmed(prompt.name.text);
  if (name.empty()) name = default_scene_name(snapshot_, prompt);
  ui_.pending.scene_list = true;
  switch (prompt.kind) {
    case ScenePrompt::Kind::New:
      close_modal(control(Action::NewScene));
      submit(CreateScene{std::move(name)});
      break;
    case ScenePrompt::Kind::Duplicate:
      close_modal(control(Action::DuplicateScene));
      submit(DuplicateScene{prompt.scene, std::move(name)});
      break;
    case ScenePrompt::Kind::Rename:
      close_modal(control(Action::RenameScene));
      submit(RenameScene{prompt.scene, std::move(name)});
      break;
    case ScenePrompt::Kind::Remove:
      close_modal(control(Action::NewScene));
      submit(RemoveScene{prompt.scene});
      break;
  }
}

// -------------------------------------------------------------- layers ----

void StudioController::set_canvas(CanvasId canvas) {
  if (ui_.canvas == canvas) return;
  cancel_drag();
  ui_.canvas = canvas;
  mark();
}

std::optional<std::array<Layer, 2>> StudioController::shown_layers(CanvasId canvas) const {
  const Scene* scene = snapshot_.scene.active_scene();
  if (!scene) return std::nullopt;
  auto layers = scene->canvas(canvas).layers;
  if (ui_.layer_edit && ui_.layer_edit->scene == scene->id && ui_.layer_edit->canvas == canvas) {
    for (auto& layer : layers) {
      if (layer.slot == ui_.layer_edit->slot) layer.rect = ui_.layer_edit->rect;
    }
  }
  return layers;
}

std::optional<LayerEdit> StudioController::current_layer(CanvasId canvas, SourceSlot slot) const {
  const Scene* scene = snapshot_.scene.active_scene();
  if (!scene || slot == SourceSlot::Microphone) return std::nullopt;
  if (ui_.layer_edit && ui_.layer_edit->scene == scene->id && ui_.layer_edit->canvas == canvas &&
      ui_.layer_edit->slot == slot) {
    return ui_.layer_edit;
  }
  const auto& layer = scene->canvas(canvas).layer(slot);
  return LayerEdit{scene->id, canvas, slot, layer.rect, layer.visible};
}

void StudioController::edit_layer(const LayerEdit& edit) {
  const auto& old = ui_.layer_edit;
  if (old && (old->scene != edit.scene || old->canvas != edit.canvas || old->slot != edit.slot)) {
    // Another layer: what is still unsent for the previous one goes out now.
    layer_in_flight_ = false;
    flush_layer();
    layer_in_flight_ = false;
    sent_layer_.reset();
  }
  ui_.layer_edit = edit;
  flush_layer();
  mark();
}

void StudioController::flush_layer() {
  if (!ui_.layer_edit || layer_in_flight_ || sent_layer_ == ui_.layer_edit) return;
  const auto& e = *ui_.layer_edit;
  sent_layer_ = e;
  layer_in_flight_ = true;
  submit(SetLayer{e.scene, e.canvas, e.slot, e.rect, e.visible});
}

void StudioController::nudge_layer(const KeyEvent& e) {
  const auto slot = selected_layer(snapshot_, ui_);
  auto layer = current_layer(ui_.canvas, slot);
  if (!layer) return;
  ui_.layer = slot;
  const float step = e.ctrl ? kBigNudge : kNudge;
  const float dx = e.key == Key::Left ? -step : e.key == Key::Right ? step : 0.0f;
  const float dy = e.key == Key::Up ? -step : e.key == Key::Down ? step : 0.0f;
  const auto rect = e.shift ? grow_layer(layer->rect, dx, dy) : move_layer(layer->rect, dx, dy);
  if (rect != layer->rect) {
    layer->rect = rect;
    edit_layer(*layer);
  }
  mark();
}

void StudioController::drag_to(float x, float y) {
  if (!drag_ || drag_->area.w <= 0 || drag_->area.h <= 0) return;
  const float px = x - drag_->x, py = y - drag_->y;
  if (!drag_->moved && std::max(std::fabs(px), std::fabs(py)) < kDragThreshold) return;
  drag_->moved = true;
  auto layer = current_layer(drag_->canvas, drag_->slot);
  if (!layer || layer->scene != drag_->scene) return;
  const float dx = px / drag_->area.w, dy = py / drag_->area.h;
  const auto rect = drag_->handle == Handle::Move
                        ? move_layer(drag_->origin, dx, dy)
                        : resize_layer(drag_->origin, drag_->handle, dx, dy);
  if (rect != layer->rect) {
    layer->rect = rect;
    edit_layer(*layer);
  }
}

// Ends a drag where it is; what was already shown is still sent.
void StudioController::cancel_drag() {
  if (!drag_) return;
  drag_.reset();
  awaiting_settle_ = true;  // the next settle() retires the shown geometry
}

// -------------------------------------------------------- destinations ----

void StudioController::open_editor(DestinationId id) {
  DestinationEditor editor;
  if (id) {
    const auto* d = snapshot_.destination(id);
    if (!d || d->busy()) return;
    editor.id = id;
    editor.name = filled(d->name);
    editor.endpoint = filled(d->destination.endpoint);
    editor.canvas = d->canvas;
  }
  cancel_drag();
  ui_.editor = std::move(editor);
  focus_ = control(Action::FieldDestinationName);
  mark();
}

void StudioController::save_destination() {
  if (!ui_.editor) return;
  const DestinationEditor& e = *ui_.editor;
  const auto* existing = e.id ? snapshot_.destination(e.id) : nullptr;
  std::string name = trimmed(e.name.text);
  if (name.empty()) name = existing ? existing->name : default_destination_name(snapshot_);
  const std::string endpoint = trimmed(e.endpoint.text);
  const std::string key = trimmed(e.key.text);
  const CanvasId canvas = e.canvas;
  const DestinationId id = e.id;
  if (existing) {
    // The core leaves an updated destination idle; during a broadcast one that
    // is on must connect again with its new settings.
    const bool restart = snapshot_.broadcasting && existing->enabled && !existing->busy();
    close_modal(control(Action::EditDestination, id));
    ui_.pending.destinations.push_back(id.value);
    submit(UpdateDestination{id, std::move(name), endpoint,
                             key.empty() ? std::nullopt : std::optional<std::string>(key), canvas});
    if (restart) {
      submit(SetDestinationEnabled{id, false});
      submit(SetDestinationEnabled{id, true});
    }
  } else {
    close_modal(control(Action::AddDestination));
    ui_.pending.destination_add = true;
    submit(AddDestination{std::move(name), endpoint, key, canvas});
  }
}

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

bool StudioController::mic_silent() const {
  return mic_quiet_since_ && clock_.now() - *mic_quiet_since_ >= kSilentAfter;
}

void StudioController::start_broadcast() {
  ui_.pending.broadcast = true;
  submit(StartBroadcast{});
}

void StudioController::activate(ControlId id) {
  const auto slot_of = [&] { return static_cast<SourceSlot>(id.arg); };
  const auto canvas_of = [&] { return static_cast<CanvasId>(id.arg); };
  const SceneId scene_of{static_cast<std::uint64_t>(id.arg)};
  const DestinationId destination_of{static_cast<std::uint64_t>(id.arg)};
  const auto destination_pending = [&] {
    const auto& p = ui_.pending.destinations;
    return std::find(p.begin(), p.end(), destination_of.value) != p.end();
  };
  switch (id.action) {
    case Action::None: break;

    case Action::SelectScene:
      if (scene_of == snapshot_.scene.active || ui_.pending.scene == scene_of) break;
      ui_.pending.scene = scene_of;
      submit(SelectScene{scene_of});
      break;
    case Action::NewScene: open_prompt(ScenePrompt::Kind::New, {}); break;
    case Action::DuplicateScene: open_prompt(ScenePrompt::Kind::Duplicate, snapshot_.scene.active); break;
    case Action::RenameScene: open_prompt(ScenePrompt::Kind::Rename, snapshot_.scene.active); break;
    case Action::RemoveScene: open_prompt(ScenePrompt::Kind::Remove, snapshot_.scene.active); break;
    case Action::ScrollScenes:
      ui_.scene_anchor = static_cast<std::size_t>(id.arg);
      mark();
      break;
    case Action::FieldSceneName: break;  // focus is enough
    case Action::ConfirmPrompt: confirm_prompt(); break;
    case Action::CancelPrompt: {
      if (!ui_.prompt) break;
      const auto kind = ui_.prompt->kind;
      close_modal(control(kind == ScenePrompt::Kind::New         ? Action::NewScene
                          : kind == ScenePrompt::Kind::Duplicate ? Action::DuplicateScene
                          : kind == ScenePrompt::Kind::Rename    ? Action::RenameScene
                                                                 : Action::RemoveScene));
      break;
    }

    case Action::EditCanvas: set_canvas(canvas_of()); break;
    case Action::Canvas:
      // From the keyboard: choose the other layer of this canvas.
      set_canvas(canvas_of());
      ui_.layer = selected_layer(snapshot_, ui_) == SourceSlot::Screen ? SourceSlot::Camera
                                                                       : SourceSlot::Screen;
      mark();
      break;
    case Action::SelectLayer:
      ui_.layer = slot_of();
      mark();
      break;
    case Action::ToggleLayer: {
      const auto slot = slot_of();
      if (ui_.pending.layer_toggle[slot_index(slot)]) break;
      auto layer = current_layer(ui_.canvas, slot);
      if (!layer) break;
      ui_.layer = slot;
      layer->visible = !layer->visible;
      ui_.pending.layer_toggle[slot_index(slot)] = true;
      edit_layer(*layer);
      break;
    }
    case Action::SwapLayers: {
      const Scene* scene = snapshot_.scene.active_scene();
      if (!scene || ui_.pending.layer_order) break;
      const bool on_top = scene->canvas(ui_.canvas).layers[1].slot == slot_of();
      ui_.layer = slot_of();
      ui_.pending.layer_order = true;
      submit(SetLayerOnTop{scene->id, ui_.canvas, slot_of(), !on_top});
      break;
    }
    case Action::FillLayer: {
      const auto slot = selected_layer(snapshot_, ui_);
      auto layer = current_layer(ui_.canvas, slot);
      if (!layer || layer->rect == LayerRect{}) break;
      ui_.layer = slot;
      layer->rect = {};
      edit_layer(*layer);
      break;
    }
    case Action::SetLayout: {
      const auto layout = static_cast<Layout>(id.arg);
      const auto v = view();
      const bool current = std::any_of(v.layouts.begin(), v.layouts.end(), [&](const LayoutOption& l) {
        return l.layout == layout && l.selected;
      });
      if (current || ui_.pending.layout == layout) break;
      // The preset replaces every layer, including one still being sent.
      cancel_drag();
      ui_.layer_edit.reset();
      sent_layer_.reset();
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
        focus_ = control(Action::ChooseSource, slot);
      } else {
        submit(ListSources{slot});
      }
      break;
    }
    case Action::CloseMenu:
      if (ui_.menu) focus_ = control(Action::ChooseSource, *ui_.menu);
      ui_.menu.reset();
      mark();
      break;
    case Action::ToggleMute:
      if (ui_.pending.mute) break;
      ui_.pending.mute = true;
      submit(SetMicMuted{!snapshot_.scene.mic.muted});
      break;
    case Action::MicGain: break;  // slider: pointer drag and arrow keys

    case Action::EditLocation: break;  // focus is enough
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

    case Action::ToggleDestination: {
      const auto* d = snapshot_.destination(destination_of);
      if (!d || destination_pending()) break;
      ui_.pending.destinations.push_back(destination_of.value);
      submit(SetDestinationEnabled{destination_of, !d->enabled});
      break;
    }
    case Action::RetryDestination: {
      const auto* d = snapshot_.destination(destination_of);
      if (!d || d->phase != StreamPhase::Failed || destination_pending()) break;
      ui_.pending.destinations.push_back(destination_of.value);
      // Off and on again is the core's retry; both are processed in one pump.
      submit(SetDestinationEnabled{destination_of, false});
      submit(SetDestinationEnabled{destination_of, true});
      break;
    }
    case Action::EditDestination: open_editor(destination_of); break;
    case Action::AddDestination: open_editor({}); break;
    case Action::ScrollDestinations:
      ui_.destination_anchor = static_cast<std::size_t>(id.arg);
      mark();
      break;
    case Action::ToggleBroadcast:
      if (ui_.pending.broadcast) break;
      if (snapshot_.broadcasting) {
        ui_.pending.broadcast = true;
        submit(StopBroadcast{});
        break;
      }
      ui_.preflight = preflight_warnings(snapshot_, mic_silent());
      if (ui_.preflight.empty()) {
        start_broadcast();
      } else {
        cancel_drag();
        focus_ = control(Action::CancelGoLive);
        mark();
      }
      break;
    case Action::ConfirmGoLive:
      if (ui_.preflight.empty()) break;
      ui_.preflight.clear();
      focus_ = control(Action::ToggleBroadcast);
      start_broadcast();
      break;
    case Action::CancelGoLive:
      ui_.preflight.clear();
      focus_ = control(Action::ToggleBroadcast);
      mark();
      break;
    case Action::OpenVideo:
      cancel_drag();
      ui_.video_dialog = true;
      focus_ = control(Action::CloseVideo);
      mark();
      break;
    case Action::CloseVideo: close_modal(control(Action::OpenVideo)); break;
    case Action::VideoResolution:
    case Action::VideoFrameRate:
    case Action::VideoBitrate: {
      if (!ui_.video_dialog) break;
      VideoSettings next = snapshot_.video;
      if (id.action == Action::VideoResolution) next.resolution = static_cast<Resolution>(id.arg);
      if (id.action == Action::VideoFrameRate) next.fps = static_cast<std::uint32_t>(id.arg);
      if (id.action == Action::VideoBitrate) next.bitrate_kbps = static_cast<std::uint32_t>(id.arg);
      if (next != snapshot_.video) submit(SetVideoSettings{next});
      break;
    }
    case Action::DestinationService: {
      if (!ui_.editor) break;
      const auto index = static_cast<std::size_t>(id.arg);
      if (index >= kStreamServices.size()) break;
      // A name or URL the user typed stays; one filled in from a service follows.
      const auto from_service = [](const std::string& text, auto member) {
        return text.empty() || std::any_of(kStreamServices.begin() + 1, kStreamServices.end(),
                                           [&](const StreamService& s) { return text == s.*member; });
      };
      const StreamService& service = kStreamServices[index];
      if (index != 0) {
        ui_.editor->endpoint = filled(service.endpoint);
        if (from_service(ui_.editor->name.text, &StreamService::name)) {
          ui_.editor->name = filled(service.name);
        }
      } else if (from_service(ui_.editor->endpoint.text, &StreamService::endpoint)) {
        ui_.editor->endpoint = {};
        if (from_service(ui_.editor->name.text, &StreamService::name)) ui_.editor->name = {};
      }
      mark();
      break;
    }
    case Action::FieldDestinationName:
    case Action::FieldEndpoint:
    case Action::FieldKey: break;  // focus is enough
    case Action::DestinationCanvas:
      if (ui_.editor) ui_.editor->canvas = canvas_of();
      mark();
      break;
    case Action::SaveDestination: save_destination(); break;
    case Action::DeleteDestination: {
      if (!ui_.editor || !ui_.editor->id) break;
      const auto target = ui_.editor->id;
      close_modal(control(Action::AddDestination));
      submit(RemoveDestination{target});
      break;
    }
    case Action::CancelDestination: {
      if (!ui_.editor) break;
      close_modal(ui_.editor->id ? control(Action::EditDestination, ui_.editor->id)
                                 : control(Action::AddDestination));
      break;
    }

    case Action::DismissNotice:
      ui_.notice.reset();
      mark();
      break;
    case Action::KeepOpen:
      ui_.close_dialog = false;
      ui_.closing = false;  // also while stopping: the outputs stop, the window stays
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
    case Action::FieldSceneName: return ui_.prompt ? &ui_.prompt->name : nullptr;
    case Action::FieldDestinationName: return ui_.editor ? &ui_.editor->name : nullptr;
    case Action::FieldEndpoint: return ui_.editor ? &ui_.editor->endpoint : nullptr;
    case Action::FieldKey: return ui_.editor ? &ui_.editor->key : nullptr;
    default: return nullptr;
  }
}

bool StudioController::wants_text_input() const {
  if (!focus_ || !is_field(focus_->action)) return false;
  // Only while the field is reachable: not behind a modal layer, not locked.
  const auto order = focus_order(view());
  return std::find(order.begin(), order.end(), *focus_) != order.end();
}

void StudioController::set_focus(std::optional<ControlId> id) {
  focus_ = id;
  if (id) {
    // Bring what the keyboard is on into view, and edit the canvas it is on.
    if (id->action == Action::SelectScene) {
      for (std::size_t i = 0; i < snapshot_.scene.scenes.size(); ++i) {
        if (control(Action::SelectScene, snapshot_.scene.scenes[i].id) == *id) ui_.scene_anchor = i;
      }
    } else if (id->action == Action::ToggleDestination || id->action == Action::RetryDestination ||
               id->action == Action::EditDestination) {
      for (std::size_t i = 0; i < snapshot_.destinations.size(); ++i) {
        if (snapshot_.destinations[i].id.value == static_cast<std::uint64_t>(id->arg)) {
          ui_.destination_anchor = i;
        }
      }
    } else if (id->action == Action::Canvas) {
      set_canvas(static_cast<CanvasId>(id->arg));
    }
  }
  mark();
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
  set_focus(order[static_cast<std::size_t>(index)]);
}

void StudioController::move_within(Action action, int step) {
  std::vector<ControlId> group;
  for (const auto& id : focus_order(view())) {
    if (id.action == action) group.push_back(id);
  }
  if (group.empty() || !focus_) return;
  const auto it = std::find(group.begin(), group.end(), *focus_);
  const auto n = static_cast<std::ptrdiff_t>(group.size());
  const std::ptrdiff_t index = it == group.end() ? 0 : (it - group.begin() + step + n) % n;
  set_focus(group[static_cast<std::size_t>(index)]);
}

void StudioController::activate_focus() {
  if (!focus_) return;
  const auto order = focus_order(view());
  if (std::find(order.begin(), order.end(), *focus_) != order.end()) activate(*focus_);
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
        const auto prev = e.ctrl ? std::size_t{0} : utf8_prev(f.text, f.cursor);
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
  const bool press = e.key == Key::Enter || e.key == Key::Space;
  const bool arrow = e.key == Key::Left || e.key == Key::Right || e.key == Key::Up || e.key == Key::Down;
  const int direction = (e.key == Key::Left || e.key == Key::Up) ? -1 : 1;

  if (v.dialog) {
    if (e.key == Key::Escape) return activate(control(Action::KeepOpen));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (arrow) return move_focus(direction);
    if (press) return activate_focus();
    return;
  }

  if (v.editor || v.prompt) {
    if (e.key == Key::Escape) {
      return activate(control(v.editor ? Action::CancelDestination : Action::CancelPrompt));
    }
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (auto* field = focused_field(); field && wants_text_input()) {
      if (e.key == Key::Enter) {
        return activate(control(v.editor ? Action::SaveDestination : Action::ConfirmPrompt));
      }
      return edit_key(e, *field);
    }
    if (arrow) return move_focus(direction);
    if (press) return activate_focus();
    return;
  }

  if (v.preflight) {
    if (e.key == Key::Escape) return activate(control(Action::CancelGoLive));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (arrow) return move_focus(direction);
    if (press) return activate_focus();
    return;
  }

  if (v.video_dialog) {
    if (e.key == Key::Escape) return activate(control(Action::CloseVideo));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (arrow) return move_focus(direction);
    if (press) return activate_focus();
    return;
  }

  if (v.menu) {
    if (e.key == Key::Escape) return activate(control(Action::CloseMenu));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (e.key == Key::Down) return move_focus(1);
    if (e.key == Key::Up) return move_focus(-1);
    if (press) activate(focus_.value_or(control(Action::CloseMenu)));
    return;
  }

  if (auto* field = focused_field(); field && wants_text_input()) {
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (e.key == Key::Escape) return set_focus(std::nullopt);
    if (e.key == Key::Enter) {
      if (field->dirty && !field->text.empty()) {
        submit(SetRecordingLocation{field->text});
        field->dirty = false;
      }
      return mark();
    }
    return edit_key(e, *field);
  }

  switch (e.key) {
    case Key::Tab: return move_focus(e.shift ? -1 : 1);
    case Key::Escape:
      if (drag_) {
        // Put the layer back where the drag began.
        auto layer = current_layer(drag_->canvas, drag_->slot);
        const auto origin = drag_->origin;
        cancel_drag();
        if (layer && layer->rect != origin) {
          layer->rect = origin;
          edit_layer(*layer);
        }
        mark();
      } else if (ui_.notice) {
        ui_.notice.reset();
        mark();
      } else if (focus_) {
        set_focus(std::nullopt);
      }
      return;
    case Key::Enter:
    case Key::Space:
      return activate_focus();
    case Key::Delete:
      if (focus_ && focus_->action == Action::SelectScene) {
        open_prompt(ScenePrompt::Kind::Remove, SceneId{static_cast<std::uint64_t>(focus_->arg)});
      }
      return;
    default: break;
  }
  if (!focus_) return;
  const auto action = focus_->action;
  if (action == Action::MicGain) {
    if (e.key == Key::Home) return step_gain(-MicSettings::kMaxGain);
    if (e.key == Key::End) return step_gain(MicSettings::kMaxGain);
    if (arrow) {
      step_gain(e.key == Key::Left || e.key == Key::Down ? -kGainStep : kGainStep);
    }
    return;
  }
  if (!arrow) return;
  if (action == Action::Canvas) return nudge_layer(e);
  const bool horizontal = e.key == Key::Left || e.key == Key::Right;
  // Segmented choices move with left and right, lists with up and down. Moving
  // focus selects nothing.
  if (horizontal && (action == Action::SetLayout || action == Action::EditCanvas)) {
    return move_within(action, direction);
  }
  if (!horizontal && (action == Action::SelectScene || action == Action::ToggleDestination ||
                      action == Action::EditDestination)) {
    return move_within(action, direction);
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

CursorShape StudioController::cursor() const {
  const auto shape = [](Handle h) {
    switch (h) {
      case Handle::Move: return CursorShape::Move;
      case Handle::TopLeft: return CursorShape::ResizeTopLeft;
      case Handle::TopRight: return CursorShape::ResizeTopRight;
      case Handle::BottomLeft: return CursorShape::ResizeBottomLeft;
      case Handle::BottomRight: return CursorShape::ResizeBottomRight;
      case Handle::None: break;
    }
    return CursorShape::Default;
  };
  if (drag_) return shape(drag_->handle);
  if (!hover_) return CursorShape::Default;
  if (is_field(hover_->action)) return CursorShape::Text;
  if (hover_->action != Action::Canvas) return CursorShape::Pointer;
  const auto canvas = static_cast<CanvasId>(hover_->arg);
  const auto area = rect_of(*hover_);
  const auto layers = shown_layers(canvas);
  if (!area || !layers) return CursorShape::Default;
  std::optional<SourceSlot> selected;
  if (canvas == ui_.canvas) selected = selected_layer(snapshot_, ui_);
  const auto hit = layer_under(area->inset(kCanvasHitMargin), *layers, selected, pointer_x_, pointer_y_);
  return hit ? shape(hit->handle) : CursorShape::Default;
}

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
  pointer_x_ = x;
  pointer_y_ = y;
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
  if (drag_) drag_to(x, y);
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
  } else if (pressed_->action == Action::Canvas) {
    const auto canvas = static_cast<CanvasId>(pressed_->arg);
    set_canvas(canvas);
    const auto hit_rect = rect_of(*pressed_);
    const auto layers = shown_layers(canvas);
    if (hit_rect && layers) {
      const Rect area = hit_rect->inset(kCanvasHitMargin);
      const auto hit = layer_under(area, *layers, selected_layer(snapshot_, ui_), x, y);
      if (hit) {
        ui_.layer = hit->slot;
        const auto layer = current_layer(canvas, hit->slot);
        if (layer) {
          drag_ = Drag{layer->scene, canvas, hit->slot, hit->handle, x, y, layer->rect, area, false};
        }
      }
    }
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
  if (pressed_ && pressed_->action == Action::Canvas) {
    cancel_drag();
    pressed_.reset();
    mark();
    return;
  }
  const auto pressed = pressed_;
  pressed_.reset();
  if (pressed && hover_ == pressed && !is_field(pressed->action)) activate(*pressed);
}

}  // namespace obsunix::ui
