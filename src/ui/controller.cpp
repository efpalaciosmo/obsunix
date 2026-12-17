#include "controller.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "text.hpp"

namespace obsunix::ui {
namespace {

bool is_field(Action a) {
  return a == Action::EditLocation || a == Action::FieldSceneName ||
         a == Action::FieldDestinationName || a == Action::FieldEndpoint || a == Action::FieldKey ||
         a == Action::FieldOverlay || a == Action::FieldClientId || a == Action::FieldClientSecret ||
         a == Action::FieldStreamTitle || a == Action::FieldStreamDescription ||
         a == Action::FieldStreamCategory;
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
  ui_.can_recover = static_cast<bool>(hooks_.recover_recording);
  ui_.can_choose_image = static_cast<bool>(hooks_.choose_image);
  ui_.typed_location = hooks_.typed_location;
  ui_.keys_saved = hooks_.keys_saved;
  ui_.can_open_uri = static_cast<bool>(hooks_.open_uri);
  if (hooks_.accounts) {
    ui_.accounts = std::make_shared<const AccountsSnapshot>(hooks_.accounts->snapshot());
  }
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
  if (pressed_ && pressed_->action == Action::SelectLayer) {
    const auto* old = snapshot_.scene.active_scene();
    const auto* now = next.scene.active_scene();
    if (switched || !old || !now ||
        old->canvas(ui_.canvas).layers[1].slot != now->canvas(ui_.canvas).layers[1].slot) {
      cancel_panel_drag();
    }
  }
  if (switched) {
    cancel_drag();
    ui_.overlay.reset();
    ui_.overlay_anchor = 0;
  } else if (const Scene* now = next.scene.active_scene()) {
    // A new overlay is chosen, so it can be placed right away.
    const Scene* before = snapshot_.scene.find(now->id);
    if (before && now->overlays.size() > before->overlays.size()) {
      ui_.overlay = now->overlays.back().id;
      ui_.overlay_anchor = 0;  // rows are listed top first
    }
  }
  if (ui_.overlay_editor) {
    const Scene* scene = next.scene.find(ui_.overlay_editor->scene);
    if (!scene || (ui_.overlay_editor->id && !scene->overlay(ui_.overlay_editor->id))) {
      ui_.overlay_editor.reset();
    }
  }
  if (next.destinations.size() > snapshot_.destinations.size()) {
    ui_.destination_anchor = next.destinations.size() - 1;
  }
  const Scene* edited = ui_.layer_edit ? next.scene.find(ui_.layer_edit->scene) : nullptr;
  if (ui_.layer_edit && (!edited || (ui_.layer_edit->overlay &&
                                     !edited->overlay(ui_.layer_edit->overlay)))) {
    cancel_drag();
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
  const auto previous = ui_.low_space_session;
  if (hooks_.low_space_session) ui_.low_space_session = hooks_.low_space_session();
  const auto usage = ui_.usage;
  if (hooks_.usage) ui_.usage = hooks_.usage();
  const auto v = view();
  std::string elapsed = v.recording.elapsed;
  for (const auto& row : v.broadcast.rows) elapsed += "|" + row.elapsed;
  if (previous != ui_.low_space_session || usage != ui_.usage || elapsed != shown_elapsed_) {
    shown_elapsed_ = elapsed;
    mark();
    return true;
  }
  return false;
}

void StudioController::recovery_finished(std::filesystem::path saved, std::string error) {
  if (!ui_.recovering) return;
  ui_.recovering = false;
  ui_.recovered_path = std::move(saved);
  ui_.recovery_error = std::move(error);
  mark();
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

void StudioController::image_chosen(std::filesystem::path file, std::string error) {
  if (!ui_.choosing_image) return;
  ui_.choosing_image = false;
  if (ui_.overlay_editor && ui_.overlay_editor->kind == OverlayKind::Image) {
    if (!error.empty()) {
      ui_.overlay_editor->error = std::move(error);
    } else if (!file.empty()) {
      ui_.overlay_editor->content = filled(file.string());
      ui_.overlay_editor->content.dirty = true;
      ui_.overlay_editor->error.clear();
      focus_ = control(Action::SaveOverlay);
    }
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

void StudioController::set_system_level(std::optional<float> level) {
  if (level) level = std::clamp(*level, 0.0f, 1.0f);
  if (level != ui_.system_level) {
    ui_.system_level = level;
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
  cancel_panel_drag();
  ui_.workspace.panels_open = false;
  leave_fullscreen();
  ui_.close_dialog = true;
  focus_ = control(Action::KeepOpen);
  mark();
  return false;
}

void StudioController::stop_outputs_for_close() {
  cancel_youtube_setup();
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
  ui_.overlay_editor.reset();
  ui_.choosing_image = false;
  ui_.accounts_dialog.reset();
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
  if (ui_.layer_edit && ui_.layer_edit->scene == scene->id && ui_.layer_edit->canvas == canvas &&
      !ui_.layer_edit->overlay) {
    for (auto& layer : layers) {
      if (layer.slot == ui_.layer_edit->slot) layer.rect = ui_.layer_edit->rect;
    }
  }
  return layers;
}

std::optional<LayerEdit> StudioController::current_layer(CanvasId canvas, SourceSlot slot) const {
  const Scene* scene = snapshot_.scene.active_scene();
  if (!scene || !has_picture(slot)) return std::nullopt;
  const auto& layer = scene->canvas(canvas).layer(slot);
  const LayerEdit confirmed{scene->id, canvas, slot, layer.rect, layer.visible, {}};
  if (ui_.layer_edit && ui_.layer_edit->same_subject(confirmed)) return ui_.layer_edit;
  return confirmed;
}

std::optional<LayerEdit> StudioController::current_overlay(CanvasId canvas, OverlayId id) const {
  const Scene* scene = snapshot_.scene.active_scene();
  const Overlay* overlay = scene ? scene->overlay(id) : nullptr;
  if (!overlay) return std::nullopt;
  const auto& box = overlay->box(canvas);
  const LayerEdit confirmed{scene->id, canvas, SourceSlot::Screen, box.rect, box.visible, id};
  if (ui_.layer_edit && ui_.layer_edit->same_subject(confirmed)) return ui_.layer_edit;
  return confirmed;
}

std::optional<LayerEdit> StudioController::current_selection() const {
  if (const auto overlay = selected_overlay(snapshot_, ui_)) {
    return current_overlay(ui_.canvas, *overlay);
  }
  return current_layer(ui_.canvas, selected_layer(snapshot_, ui_));
}

void StudioController::select(const LayerEdit& subject) {
  if (subject.overlay) {
    ui_.overlay = subject.overlay;
  } else {
    ui_.overlay.reset();
    ui_.layer = subject.slot;
  }
}

std::optional<StudioController::Grab> StudioController::grab_at(CanvasId canvas, const Rect& area,
                                                                float x, float y) const {
  const Scene* scene = snapshot_.scene.active_scene();
  const auto layers = shown_layers(canvas);
  if (!scene || !layers) return std::nullopt;
  // The corners of what is chosen come first, then overlays, then the sources.
  std::optional<OverlayId> chosen;
  std::optional<SourceSlot> chosen_layer;
  if (canvas == ui_.canvas) {
    chosen = selected_overlay(snapshot_, ui_);
    if (!chosen) chosen_layer = selected_layer(snapshot_, ui_);
  }
  if (chosen) {
    const auto box = current_overlay(canvas, *chosen);
    if (box && box->visible) {
      if (const auto corner = corner_at(area, box->rect, x, y)) {
        return Grab{SourceSlot::Screen, *chosen, *corner};
      }
    }
  }
  const auto layer = layer_under(area, *layers, chosen_layer, x, y);
  if (layer && layer->handle != Handle::Move) return Grab{layer->slot, {}, layer->handle};
  for (auto it = scene->overlays.rbegin(); it != scene->overlays.rend(); ++it) {
    const auto box = current_overlay(canvas, it->id);
    if (box && box->visible && layer_box(area, box->rect).contains(x, y)) {
      return Grab{SourceSlot::Screen, it->id, Handle::Move};
    }
  }
  if (layer) return Grab{layer->slot, {}, layer->handle};
  return std::nullopt;
}

void StudioController::edit_layer(const LayerEdit& edit) {
  const auto& old = ui_.layer_edit;
  if (old && !old->same_subject(edit)) {
    // Another layer: what is still unsent for the previous one goes out now.
    layer_in_flight_ = false;
    flush_layer();
    layer_in_flight_ = false;
    sent_layer_.reset();
  }
  ui_.layer_edit = edit;
  ui_.layer_edit->gesture = drag_ ? gesture_ : 0;
  flush_layer();
  mark();
}

void StudioController::flush_layer() {
  if (!ui_.layer_edit || layer_in_flight_ || sent_layer_ == ui_.layer_edit) return;
  const auto& e = *ui_.layer_edit;
  sent_layer_ = e;
  layer_in_flight_ = true;
  if (e.overlay) {
    submit(SetOverlayBox{e.scene, e.canvas, e.overlay, e.rect, e.visible, e.gesture});
  } else {
    submit(SetLayer{e.scene, e.canvas, e.slot, e.rect, e.visible, e.gesture});
  }
}

void StudioController::nudge_layer(const KeyEvent& e) {
  auto layer = current_selection();
  if (!layer) return;
  select(*layer);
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
  auto layer = drag_->overlay ? current_overlay(drag_->canvas, drag_->overlay)
                              : current_layer(drag_->canvas, drag_->slot);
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

// ------------------------------------------------------------ overlays ----

void StudioController::open_overlay_editor(OverlayId id, OverlayKind kind) {
  const Scene* scene = snapshot_.scene.active_scene();
  if (!scene) return;
  OverlayEditor editor;
  editor.scene = scene->id;
  editor.kind = kind;
  if (id) {
    const Overlay* overlay = scene->overlay(id);
    if (!overlay) return;
    editor.id = id;
    editor.kind = overlay->kind;
    editor.content = filled(overlay->content);
    editor.color = overlay->color;
    editor.backdrop = overlay->backdrop;
  }
  cancel_drag();
  const bool browse = editor.kind == OverlayKind::Image && hooks_.choose_image;
  ui_.overlay_editor = std::move(editor);
  focus_ = control(browse ? Action::BrowseImage : Action::FieldOverlay);
  mark();
}

void StudioController::save_overlay() {
  if (!ui_.overlay_editor) return;
  OverlayEditor& e = *ui_.overlay_editor;
  std::string content = e.kind == OverlayKind::Text ? e.content.text : trimmed(e.content.text);
  if (trimmed(content).empty()) return;
  if (content.size() > kMaxOverlayText) {
    e.error = e.kind == OverlayKind::Text ? "That text is too long." : "That path is too long.";
    return mark();
  }
  const Scene* scene = snapshot_.scene.find(e.scene);
  const Overlay* existing = scene && e.id ? scene->overlay(e.id) : nullptr;
  if (e.kind == OverlayKind::Image && hooks_.import_image &&
      (!existing || existing->content != content)) {
    const auto kept = hooks_.import_image(content);
    if (kept.empty()) {
      e.error = "That file is not a PNG or JPEG picture that can be read.";
      return mark();
    }
    content = kept.string();
  }
  const SceneId in = e.scene;
  const OverlayId id = e.id;
  const auto kind = e.kind;
  const auto color = e.color;
  const bool backdrop = e.backdrop;
  close_modal(control(kind == OverlayKind::Text ? Action::AddTextOverlay : Action::AddImageOverlay));
  ui_.pending.overlay_list = true;
  if (id) {
    focus_ = control(Action::EditOverlay, id);
    submit(UpdateOverlay{in, id, std::move(content), color, backdrop});
  } else {
    submit(AddOverlay{in, kind, std::move(content), color, backdrop});
  }
}

// ------------------------------------------------------------ accounts ----

bool StudioController::poll_accounts() {
  if (!hooks_.accounts) return false;
  if (ui_.accounts && ui_.accounts->revision == hooks_.accounts->revision()) return false;
  ui_.accounts = std::make_shared<const AccountsSnapshot>(hooks_.accounts->snapshot());
  sync_accounts_dialog();
  follow_youtube();
  mark();
  return true;
}

bool StudioController::youtube_signed_in() const {
  return ui_.accounts &&
         ui_.accounts->account(Platform::YouTube).sign_in == SignInState::SignedIn;
}

void StudioController::request_youtube_destination() {
  if (ui_.preparing_live || youtube_destination(snapshot_)) return;
  awaiting_ingest_ = true;
  hooks_.accounts->prepare_live(std::nullopt);
}

bool StudioController::needs_youtube(const DestinationState& destination) const {
  return destination.name == kYouTubeDestination && youtube_signed_in();
}

void StudioController::review_youtube(std::vector<Command> then) {
  if (ui_.preparing_live || ui_.youtube_review) return;
  cancel_drag();
  const auto& next = ui_.accounts->account(Platform::YouTube).next_broadcast;
  ui_.youtube_review = YouTubeReview{filled(next.title), filled(next.description), next.visibility};
  after_live_ = std::move(then);
  set_focus(control(Action::FieldStreamTitle));
}

void StudioController::confirm_youtube() {
  auto settings = ui_.youtube_review->details();
  if (!youtube_signed_in() || !settings.error().empty()) return;
  ui_.youtube_review.reset();
  ui_.preflight.clear();
  focus_ = control(Action::ToggleBroadcast);
  awaiting_ingest_ = false;
  ui_.preparing_live = true;
  ui_.notice.reset();
  hooks_.accounts->prepare_live(std::move(settings));
  mark();
  poll_accounts();
}

void StudioController::cancel_youtube_setup() {
  if (!ui_.preparing_live) return;
  ui_.preparing_live = false;
  after_live_.clear();
  hooks_.accounts->set_chat(Platform::YouTube, false);
  mark();
}

void StudioController::follow_youtube() {
  const AccountState& youtube = ui_.accounts->account(Platform::YouTube);
  const bool signed_in = youtube.sign_in == SignInState::SignedIn;
  if (add_after_sign_in_ && signed_in) {
    add_after_sign_in_ = false;
    request_youtube_destination();  // its answer arrives with a later wake
    return;
  }
  if (!awaiting_ingest_ && !ui_.preparing_live) return;
  if (youtube.live == LiveSetup::Preparing) return;
  const auto ingest = youtube.live == LiveSetup::Ready ? hooks_.accounts->ingest() : std::nullopt;
  const bool going_live = ui_.preparing_live;
  awaiting_ingest_ = false;
  ui_.preparing_live = false;
  const auto then = std::exchange(after_live_, {});
  if (!ingest) {
    const std::string why = !signed_in ? "Sign in to YouTube again." : youtube.live_note;
    ui_.notice = Notice{"YouTube is not ready. " + why +
                            (going_live ? " Turn that destination off to go live without it." : ""),
                        Tone::Warn};
    return;
  }
  const DestinationState* d = youtube_destination(snapshot_);
  if (!going_live) {
    if (d) return;
    ui_.pending.destination_add = true;
    submit(AddDestination{kYouTubeDestination, ingest->endpoint, ingest->key,
                          CanvasId::Horizontal});
    return;
  }
  if (d && !d->busy()) {
    submit(UpdateDestination{d->id, d->name, ingest->endpoint, ingest->key, d->canvas});
  }
  for (const auto& command : then) {
    if (std::holds_alternative<StartBroadcast>(command)) ui_.pending.broadcast = true;
    submit(command);
  }
  ui_.chat_tab = true;
}

// Fields follow what the platform reports until the user types in them.
void StudioController::sync_accounts_dialog() {
  if (!ui_.accounts || !ui_.accounts_dialog) return;
  AccountsDialog& d = *ui_.accounts_dialog;
  const AccountState& a = ui_.accounts->account(d.platform);
  const auto follow = [](FieldState& field, const std::string& value) {
    if (!field.dirty && field.text != value) field = filled(value);
  };
  follow(d.client_id, a.client_id);
  follow(d.title, a.title);
  follow(d.category, a.category);
}

void StudioController::open_accounts(Platform platform) {
  if (!ui_.accounts) return;
  cancel_drag();
  AccountsDialog dialog;
  dialog.platform = platform;
  ui_.accounts_dialog = std::move(dialog);
  sync_accounts_dialog();
  focus_ = control(Action::CloseAccounts);
  if (ui_.accounts->account(platform).sign_in == SignInState::SignedIn) {
    hooks_.accounts->refresh_info(platform);
    poll_accounts();
  }
  mark();
}

void StudioController::accounts_action(ControlId id) {
  if (!hooks_.accounts || !ui_.accounts) return;
  switch (id.action) {
    case Action::BroadcastTab:
      ui_.chat_tab = id.arg != 0;
      break;
    case Action::ToggleChat: {
      const auto platform = static_cast<Platform>(id.arg);
      hooks_.accounts->set_chat(platform,
                                ui_.accounts->account(platform).chat == ChatLink::Off);
      break;
    }
    case Action::OpenAccounts: {
      // Open on the platform that is in use, if only one is.
      const bool youtube =
          ui_.accounts->account(Platform::YouTube).sign_in == SignInState::SignedIn &&
          ui_.accounts->account(Platform::Twitch).sign_in != SignInState::SignedIn;
      open_accounts(youtube ? Platform::YouTube : Platform::Twitch);
      break;
    }
    case Action::AccountsPlatform:
      open_accounts(static_cast<Platform>(id.arg));
      focus_ = id;
      break;
    case Action::CloseAccounts: close_modal(control(Action::OpenAccounts)); break;
    default: {
      if (!ui_.accounts_dialog) break;
      AccountsDialog& d = *ui_.accounts_dialog;
      const AccountState& a = ui_.accounts->account(d.platform);
      if (id.action == Action::SignIn) {
        if (d.platform == Platform::YouTube) add_after_sign_in_ = true;
        hooks_.accounts->configure(d.platform, trimmed(d.client_id.text),
                                   trimmed(d.client_secret.text));
        hooks_.accounts->sign_in(d.platform);
        d.client_secret = {};
        focus_ = control(Action::CloseAccounts);
      } else if (id.action == Action::CancelSignIn) {
        if (d.platform == Platform::YouTube) add_after_sign_in_ = false;
        hooks_.accounts->cancel_sign_in(d.platform);
      } else if (id.action == Action::SignOut) {
        if (d.platform == Platform::YouTube) add_after_sign_in_ = false;
        hooks_.accounts->sign_out(d.platform);
        d.title = {};
        d.category = {};
      } else if (id.action == Action::ChooseVisibility) {
        hooks_.accounts->set_visibility(static_cast<Visibility>(id.arg));
      } else if (id.action == Action::AddAccountDestination) {
        request_youtube_destination();
      } else if (id.action == Action::OpenVerification) {
        if (hooks_.open_uri && a.verification_url.starts_with("https://")) {
          hooks_.open_uri(a.verification_url);
        }
      } else if (id.action == Action::UpdateStreamInfo) {
        // An unchanged category is not looked up again.
        const std::string category = trimmed(d.category.text);
        hooks_.accounts->set_stream_info(d.platform, trimmed(d.title.text),
                                         category == a.category ? std::string() : category);
      }
      break;
    }
  }
  poll_accounts();
  mark();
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
  if (ui_.pending.recording_start || ui_.choosing_recording_folder || ui_.recovering) return;
  ui_.recovered_path.clear();
  ui_.recovery_error.clear();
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
  const DestinationState* youtube = youtube_destination(snapshot_);
  if (youtube && youtube->enabled && needs_youtube(*youtube)) {
    return review_youtube({StartBroadcast{}});
  }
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
    case Action::Fullscreen:
      if (fullscreen()) return leave_fullscreen();
      if (drag_ || dragging_gain_ || pressed_) break;
      ui_.workspace.fullscreen = true;
      // Wayland can deliver more input before the next frame callback.
      // Never route it to the controls from the previous mode.
      hits_.clear();
      hover_.reset();
      set_focus(control(Action::Fullscreen));
      break;
    case Action::Panels:
      ui_.workspace.panels_open = !ui_.workspace.panels_open;
      set_focus(ui_.workspace.panels_open ? control(Action::TogglePanel, Scenes) : id);
      break;
    case Action::TogglePanel:
      ui_.workspace.dock.toggle(static_cast<std::size_t>(id.arg));
      mark();
      break;
    case Action::ResetPanels:
      ui_.workspace.dock = {};
      mark();
      break;
    case Action::ResizePanel:
    case Action::ResizeDock: break;

    case Action::UndoScene:
    case Action::RedoScene: {
      const bool undo = id.action == Action::UndoScene;
      if (drag_ || ui_.pending.scene_list) break;
      if (undo ? !snapshot_.scene.can_undo && !ui_.layer_edit : !snapshot_.scene.can_redo) break;
      // Queue the last position before undo, even between release and settle.
      layer_in_flight_ = false;
      flush_layer();
      ui_.layer_edit.reset();
      sent_layer_.reset();
      ui_.pending.scene_list = true;
      if (undo) submit(UndoSceneEdit{});
      else submit(RedoSceneEdit{});
      break;
    }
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
    case Action::Canvas: {
      // From the keyboard: choose what comes next on this canvas.
      set_canvas(canvas_of());
      const Scene* scene = snapshot_.scene.active_scene();
      if (!scene) break;
      const auto chosen = selected_overlay(snapshot_, ui_);
      if (chosen) {
        std::size_t next = 0;
        while (next < scene->overlays.size() && scene->overlays[next].id != *chosen) ++next;
        if (++next < scene->overlays.size()) {
          ui_.overlay = scene->overlays[next].id;
        } else {
          ui_.overlay.reset();
          ui_.layer = SourceSlot::Screen;
        }
      } else if (selected_layer(snapshot_, ui_) == SourceSlot::Screen) {
        ui_.layer = SourceSlot::Camera;
      } else if (!scene->overlays.empty()) {
        ui_.overlay = scene->overlays.front().id;
      } else {
        ui_.layer = SourceSlot::Screen;
      }
      mark();
      break;
    }
    case Action::SelectLayer:
      ui_.overlay.reset();
      ui_.layer = slot_of();
      mark();
      break;
    case Action::SelectOverlay:
      ui_.overlay = OverlayId{static_cast<std::uint64_t>(id.arg)};
      mark();
      break;
    case Action::ToggleOverlay: {
      const OverlayId overlay{static_cast<std::uint64_t>(id.arg)};
      if (ui_.pending.overlay_toggle == overlay) break;
      auto box = current_overlay(ui_.canvas, overlay);
      if (!box) break;
      ui_.overlay = overlay;
      box->visible = !box->visible;
      ui_.pending.overlay_toggle = overlay;
      edit_layer(*box);
      break;
    }
    case Action::EditOverlay:
      open_overlay_editor(OverlayId{static_cast<std::uint64_t>(id.arg)}, OverlayKind::Text);
      break;
    case Action::AddTextOverlay: open_overlay_editor({}, OverlayKind::Text); break;
    case Action::AddImageOverlay: open_overlay_editor({}, OverlayKind::Image); break;
    case Action::ScrollOverlays:
      ui_.overlay_anchor = static_cast<std::size_t>(id.arg);
      mark();
      break;
    case Action::FieldOverlay: break;  // focus is enough
    case Action::OverlayColor:
      if (ui_.overlay_editor) ui_.overlay_editor->color = static_cast<TextColor>(id.arg);
      mark();
      break;
    case Action::OverlayBackdrop:
      if (ui_.overlay_editor) ui_.overlay_editor->backdrop = id.arg != 0;
      mark();
      break;
    case Action::BrowseImage:
      if (ui_.overlay_editor && hooks_.choose_image && !ui_.choosing_image) {
        ui_.choosing_image = true;
        mark();
        hooks_.choose_image();
      }
      break;
    case Action::SaveOverlay: save_overlay(); break;
    case Action::DeleteOverlay: {
      if (!ui_.overlay_editor || !ui_.overlay_editor->id) break;
      const SceneId in = ui_.overlay_editor->scene;
      const OverlayId target = ui_.overlay_editor->id;
      close_modal(control(Action::AddTextOverlay));
      ui_.pending.overlay_list = true;
      submit(RemoveOverlay{in, target});
      break;
    }
    case Action::CancelOverlay: {
      if (!ui_.overlay_editor) break;
      const auto& e = *ui_.overlay_editor;
      close_modal(e.id ? control(Action::EditOverlay, e.id)
                  : control(e.kind == OverlayKind::Text ? Action::AddTextOverlay
                                                        : Action::AddImageOverlay));
      break;
    }
    case Action::ToggleLayer: {
      const auto slot = slot_of();
      if (ui_.pending.layer_toggle[slot_index(slot)]) break;
      auto layer = current_layer(ui_.canvas, slot);
      if (!layer) break;
      select(*layer);
      layer->visible = !layer->visible;
      ui_.pending.layer_toggle[slot_index(slot)] = true;
      edit_layer(*layer);
      break;
    }
    case Action::SwapLayers: {
      const Scene* scene = snapshot_.scene.active_scene();
      if (!scene || ui_.pending.layer_order) break;
      const bool on_top = scene->canvas(ui_.canvas).layers[1].slot == slot_of();
      ui_.overlay.reset();
      ui_.layer = slot_of();
      ui_.pending.layer_order = true;
      submit(SetLayerOnTop{scene->id, ui_.canvas, slot_of(), !on_top});
      break;
    }
    case Action::FillLayer: {
      auto layer = current_selection();
      if (!layer || layer->rect == LayerRect{}) break;
      select(*layer);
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
    case Action::ToggleMicDenoise:
      if (ui_.pending.denoise) break;
      ui_.pending.denoise = true;
      submit(SetMicNoiseSuppression{!snapshot_.scene.mic.noise_suppression});
      break;
    case Action::ToggleMute:
      if (ui_.pending.mute) break;
      ui_.pending.mute = true;
      submit(SetMicMuted{!snapshot_.scene.mic.muted});
      break;
    case Action::MicGain: break;  // slider: pointer drag and arrow keys
    case Action::ToggleSystemMute:
      if (ui_.pending.system_mute) break;
      ui_.pending.system_mute = true;
      submit(SetSystemMuted{!snapshot_.scene.system_audio.muted});
      break;
    case Action::SystemGain: break;  // likewise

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
    case Action::RecoverRecording:
      if (const auto button = view().recording.recover; button && button->enabled) {
        ui_.recovering = true;
        ui_.recovered_path.clear();
        ui_.recovery_error.clear();
        mark();
        hooks_.recover_recording(ui_.location.text);
      }
      break;
    case Action::ChooseRecordingFolder:
      if (const auto button = view().recording.choose_folder; button && button->enabled) {
        ui_.choosing_recording_folder = true;
        mark();
        hooks_.choose_recording_folder();
      }
      break;
    case Action::OpenFolder:
      if (hooks_.open_folder) {
        const auto& r = snapshot_.recording;
        if (!ui_.recovered_path.empty()) hooks_.open_folder(ui_.recovered_path.parent_path());
        else if (r.saved_path) hooks_.open_folder(r.saved_path->parent_path());
        else if (r.partial_path) hooks_.open_folder(r.partial_path->parent_path());
      }
      break;

    case Action::ToggleDestination: {
      const auto* d = snapshot_.destination(destination_of);
      if (!d || destination_pending()) break;
      if (snapshot_.broadcasting && !d->enabled && needs_youtube(*d)) {
        review_youtube({SetDestinationEnabled{destination_of, true}});
        break;
      }
      ui_.pending.destinations.push_back(destination_of.value);
      submit(SetDestinationEnabled{destination_of, !d->enabled});
      break;
    }
    case Action::RetryDestination: {
      const auto* d = snapshot_.destination(destination_of);
      if (!d || d->phase != StreamPhase::Failed || destination_pending()) break;
      if (needs_youtube(*d)) {
        review_youtube({SetDestinationEnabled{destination_of, false},
                            SetDestinationEnabled{destination_of, true}});
        break;
      }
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
        cancel_youtube_setup();
        ui_.pending.broadcast = true;
        submit(StopBroadcast{});
        break;
      }
      if (ui_.preparing_live) {
        cancel_youtube_setup();
        break;
      }
      ui_.preflight = preflight_warnings(snapshot_, mic_silent());
      if (const auto* d = youtube_destination(snapshot_);
          d && d->enabled && ui_.accounts && !youtube_signed_in()) {
        ui_.preflight.push_back("YouTube is signed out: no broadcast will be created there");
      }
      if (const auto* d = youtube_destination(snapshot_); d && d->enabled && needs_youtube(*d)) {
        review_youtube({StartBroadcast{}});
      } else if (ui_.preflight.empty()) {
        start_broadcast();
      } else {
        cancel_drag();
        focus_ = control(Action::CancelGoLive);
        mark();
      }
      break;
    case Action::ConfirmGoLive:
      if (ui_.youtube_review) return confirm_youtube();
      if (ui_.preflight.empty()) break;
      ui_.preflight.clear();
      focus_ = control(Action::ToggleBroadcast);
      start_broadcast();
      break;
    case Action::CancelGoLive:
      ui_.youtube_review.reset();
      after_live_.clear();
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

    case Action::BroadcastTab:
    case Action::ToggleChat:
    case Action::OpenAccounts:
    case Action::AccountsPlatform:
    case Action::SignIn:
    case Action::CancelSignIn:
    case Action::SignOut:
    case Action::OpenVerification:
    case Action::UpdateStreamInfo:
    case Action::AddAccountDestination:
    case Action::CloseAccounts: accounts_action(id); break;
    case Action::ChooseVisibility:
      if (!ui_.youtube_review) return accounts_action(id);
      ui_.youtube_review->visibility = static_cast<Visibility>(id.arg);
      mark();
      break;
    case Action::FieldClientId:
    case Action::FieldStreamDescription:
    case Action::FieldClientSecret:
    case Action::FieldStreamTitle:
    case Action::FieldStreamCategory: break;  // focus is enough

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
    case Action::FieldOverlay:
      return ui_.overlay_editor ? &ui_.overlay_editor->content : nullptr;
    case Action::FieldClientId:
      return ui_.accounts_dialog ? &ui_.accounts_dialog->client_id : nullptr;
    case Action::FieldClientSecret:
      return ui_.accounts_dialog ? &ui_.accounts_dialog->client_secret : nullptr;
    case Action::FieldStreamDescription:
      return ui_.youtube_review ? &ui_.youtube_review->description : nullptr;
    case Action::FieldStreamTitle:
      if (ui_.youtube_review) return &ui_.youtube_review->title;
      return ui_.accounts_dialog ? &ui_.accounts_dialog->title : nullptr;
    case Action::FieldStreamCategory:
      return ui_.accounts_dialog ? &ui_.accounts_dialog->category : nullptr;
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

float StudioController::gain_of(SourceSlot slot) const {
  return slot == SourceSlot::Microphone ? snapshot_.scene.mic.gain
                                        : snapshot_.scene.system_audio.gain;
}

void StudioController::send_gain(SourceSlot slot, float gain) {
  ui_.pending.gain = true;
  if (slot == SourceSlot::Microphone) {
    submit(SetMicGain{gain});
  } else {
    submit(SetSystemGain{gain});
  }
}

void StudioController::step_gain(SourceSlot slot, float delta) {
  const bool following = ui_.gain_drag && ui_.gain_slot == slot;
  const float base = following ? *ui_.gain_drag : gain_of(slot);
  const float next = std::clamp(base + delta, 0.0f, MicSettings::kMaxGain);
  if (next == base && following) return;
  ui_.gain_slot = slot;
  ui_.gain_drag = next;
  send_gain(slot, next);
}

void StudioController::key_press(const KeyEvent& e) {
  const auto v = view();
  const bool press = e.key == Key::Enter || e.key == Key::Space;
  const bool arrow = e.key == Key::Left || e.key == Key::Right || e.key == Key::Up || e.key == Key::Down;
  const int direction = (e.key == Key::Left || e.key == Key::Up) ? -1 : 1;

  if (dock_origin_ || (pressed_ && pressed_->action == Action::SelectLayer)) {
    if (e.key == Key::Escape) cancel_panel_drag();
    return;
  }
  if (v.dialog) {
    if (e.key == Key::Escape) return activate(control(Action::KeepOpen));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (arrow) return move_focus(direction);
    if (press) return activate_focus();
    return;
  }

  if (v.editor || v.prompt || v.overlay_editor || v.accounts_dialog) {
    const Action cancel = v.editor           ? Action::CancelDestination
                          : v.prompt         ? Action::CancelPrompt
                          : v.overlay_editor ? Action::CancelOverlay
                                             : Action::CloseAccounts;
    const Action confirm = v.editor           ? Action::SaveDestination
                           : v.prompt         ? Action::ConfirmPrompt
                           : v.overlay_editor ? Action::SaveOverlay
                           : v.accounts_dialog->primary && v.accounts_dialog->primary->enabled
                               ? v.accounts_dialog->primary_action
                               : Action::None;
    if (e.key == Key::Escape) return activate(control(cancel));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (auto* field = focused_field(); field && wants_text_input()) {
      if (e.key == Key::Enter) return activate(control(confirm));
      return edit_key(e, *field);
    }
    if (arrow) return move_focus(direction);
    if (press) return activate_focus();
    return;
  }

  if (v.preflight) {
    if (e.key == Key::Escape) return activate(control(Action::CancelGoLive));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (auto* field = focused_field(); field && wants_text_input()) {
      if (e.key == Key::Enter) {
        if (focus_->action == Action::FieldStreamDescription) return text_input("\n");
        return move_focus(1);
      }
      return edit_key(e, *field);
    }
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

  if (v.workspace.panels_open) {
    if (e.key == Key::Escape) return activate(control(Action::Panels));
    if (e.key == Key::Tab) return move_focus(e.shift ? -1 : 1);
    if (arrow) return move_focus(direction);
    if (press) activate_focus();
    return;
  }
  if (fullscreen()) {
    if (e.key == Key::Escape || e.key == Key::F11 || press) leave_fullscreen();
    return;
  }
  if (e.key == Key::F11) return activate(control(Action::Fullscreen));
  if (focus_ && arrow) {
    const bool horizontal = e.key == Key::Left || e.key == Key::Right;
    if (focus_->action == (horizontal ? Action::ResizePanel : Action::ResizeDock)) {
      return resize_panel(*focus_, ui_.workspace.dock, static_cast<float>(direction) * 12);
    }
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

  if (e.ctrl && !e.alt && (e.key == Key::Z || e.key == Key::Y)) {
    return activate(control(e.shift || e.key == Key::Y ? Action::RedoScene : Action::UndoScene));
  }
  switch (e.key) {
    case Key::Tab: return move_focus(e.shift ? -1 : 1);
    case Key::Escape:
      if (drag_) {
        // Put the layer back where the drag began.
        auto layer = drag_->overlay ? current_overlay(drag_->canvas, drag_->overlay)
                                    : current_layer(drag_->canvas, drag_->slot);
        const auto origin = drag_->origin;
        if (layer && layer->rect != origin) {
          layer->rect = origin;
          edit_layer(*layer);
        }
        cancel_drag();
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
  if (action == Action::MicGain || action == Action::SystemGain) {
    const auto slot =
        action == Action::MicGain ? SourceSlot::Microphone : SourceSlot::SystemAudio;
    if (e.key == Key::Home) return step_gain(slot, -MicSettings::kMaxGain);
    if (e.key == Key::End) return step_gain(slot, MicSettings::kMaxGain);
    if (arrow) {
      step_gain(slot, e.key == Key::Left || e.key == Key::Down ? -kGainStep : kGainStep);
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
  if (!horizontal && (action == Action::SelectScene || action == Action::SelectOverlay ||
                      action == Action::ToggleDestination ||
                      action == Action::EditDestination)) {
    return move_within(action, direction);
  }
}

void StudioController::text_input(std::string_view utf8) {
  auto* field = focused_field();
  if (!field || !wants_text_input() || utf8.empty()) return;
  const bool multiline = focus_->action == Action::FieldStreamDescription;
  std::string clean;
  for (std::size_t i = 0; i < utf8.size();) {
    const auto start = i;
    const char32_t cp = utf8_decode(utf8, i);
    if (multiline && cp == '\n') clean += '\n';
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

void StudioController::set_hits(std::vector<Hit> hits, Size window) {
  hits_ = std::move(hits);
  window_ = window;
}

void StudioController::leave_fullscreen() {
  if (!fullscreen()) return;
  ui_.workspace.fullscreen = false;
  hits_.clear();
  pressed_.reset();
  hover_.reset();
  set_focus(control(Action::Fullscreen));
}

void StudioController::resize_panel(ControlId id, const Dock& origin, float delta) {
  auto& dock = ui_.workspace.dock;
  dock = origin;
  if (id.action == Action::ResizeDock) {
    const float available = window_.h - kStatusH;
    dock.preferred_height = std::clamp(origin.height(available) - std::round(delta),
                                       Dock::min_height, std::max(Dock::min_height, available - Dock::min_stage));
  } else {
    dock.resize(static_cast<std::size_t>(id.arg), delta, window_.w);
  }
  mark();
}

void StudioController::cancel_panel_drag() {
  if (dock_origin_) ui_.workspace.dock = *dock_origin_;
  dock_origin_.reset();
  ui_.workspace.dragging_source.reset();
  ui_.workspace.can_drop = false;
  pressed_.reset();
  mark();
}

void StudioController::update_source_drag(float x, float y) {
  auto& workspace = ui_.workspace;
  if (!workspace.dragging_source && std::hypot(x - press_x_, y - press_y_) < kDragThreshold) return;
  const auto slot = static_cast<SourceSlot>(pressed_->arg);
  workspace.dragging_source = slot;
  const auto other = slot == SourceSlot::Screen ? SourceSlot::Camera : SourceSlot::Screen;
  const auto name = rect_of(control(Action::SelectLayer, other));
  const auto device = rect_of(control(Action::ChooseSource, other));
  // Dropping anywhere on the other source (including its device picker)
  // moves the dragged row. No other control fires on release.
  const auto eye = rect_of(control(Action::ToggleLayer, other));
  workspace.can_drop = name && device && eye && x >= name->x && x < eye->right() &&
                       y >= name->y && y < device->bottom();
  mark();
}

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
  if (ui_.workspace.dragging_source) return CursorShape::Move;
  const auto target = dock_origin_ ? pressed_ : hover_;
  if (target && target->action == Action::ResizePanel) return CursorShape::ResizeWidth;
  if (target && target->action == Action::ResizeDock) return CursorShape::ResizeHeight;
  if (!hover_) return CursorShape::Default;
  if (is_field(hover_->action)) return CursorShape::Text;
  if (hover_->action != Action::Canvas) return CursorShape::Pointer;
  const auto canvas = static_cast<CanvasId>(hover_->arg);
  const auto area = rect_of(*hover_);
  if (!area) return CursorShape::Default;
  const auto hit = grab_at(canvas, area->inset(kCanvasHitMargin), pointer_x_, pointer_y_);
  return hit ? shape(hit->handle) : CursorShape::Default;
}

void StudioController::set_gain_from_x(float x, bool final) {
  const auto rect = rect_of(control(ui_.gain_slot == SourceSlot::Microphone ? Action::MicGain
                                                                            : Action::SystemGain));
  if (!rect || rect->w <= 0) return;
  float gain = std::clamp((x - rect->x) / rect->w, 0.0f, 1.0f) * MicSettings::kMaxGain;
  gain = std::round(gain / 0.01f) * 0.01f;  // whole percent
  ui_.gain_drag = gain;
  if (std::fabs(gain - last_gain_sent_) >= 0.005f || final) {
    if (gain != last_gain_sent_) {
      last_gain_sent_ = gain;
      send_gain(ui_.gain_slot, gain);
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
  if (dock_origin_ && pressed_) {
    resize_panel(*pressed_, *dock_origin_,
                 pressed_->action == Action::ResizeDock ? y - press_y_ : x - press_x_);
  }
  if (pressed_ && pressed_->action == Action::SelectLayer) update_source_drag(x, y);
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
  press_x_ = x;
  press_y_ = y;
  if (!pressed_) {
    // A click on empty space closes an open menu and drops focus.
    if (ui_.menu) activate(control(Action::CloseMenu));
    if (ui_.workspace.panels_open) activate(control(Action::Panels));
    return;
  }
  focus_ = pressed_;
  if (pressed_->action == Action::ResizePanel || pressed_->action == Action::ResizeDock) {
    dock_origin_ = ui_.workspace.dock;
  } else if (pressed_->action == Action::MicGain || pressed_->action == Action::SystemGain) {
    ui_.gain_slot = pressed_->action == Action::MicGain ? SourceSlot::Microphone
                                                        : SourceSlot::SystemAudio;
    dragging_gain_ = true;
    last_gain_sent_ = -1.0f;
    set_gain_from_x(x, false);
  } else if (pressed_->action == Action::Canvas) {
    const auto canvas = static_cast<CanvasId>(pressed_->arg);
    set_canvas(canvas);
    const auto hit_rect = rect_of(*pressed_);
    if (hit_rect) {
      const Rect area = hit_rect->inset(kCanvasHitMargin);
      if (const auto hit = grab_at(canvas, area, x, y)) {
        const auto layer = hit->overlay ? current_overlay(canvas, hit->overlay)
                                        : current_layer(canvas, hit->slot);
        if (layer) {
          select(*layer);
          ++gesture_;
          drag_ = Drag{layer->scene, canvas, hit->slot, hit->overlay, hit->handle,
                       x,            y,      layer->rect, area,       false};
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
  if (dock_origin_) {
    dock_origin_.reset();
    pressed_.reset();
    mark();
    return;
  }
  if (ui_.workspace.dragging_source) {
    const auto slot = *ui_.workspace.dragging_source;
    const bool dropped = ui_.workspace.can_drop;
    cancel_panel_drag();
    if (dropped) activate(control(Action::SwapLayers, slot));
    return;
  }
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
