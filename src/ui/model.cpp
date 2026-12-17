#include "model.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "text.hpp"

namespace obsunix::ui {
namespace {

using std::string;

constexpr std::size_t slot_i(SourceSlot s) { return slot_index(s); }

string percent(float gain) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%d%%", static_cast<int>(gain * 100.0f + 0.5f));
  return buf;
}

bool recording_busy(RecordingPhase p) {
  return p == RecordingPhase::Starting || p == RecordingPhase::Recording ||
         p == RecordingPhase::Finalizing;
}

bool contains(const std::vector<std::uint64_t>& ids, std::uint64_t id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

SourceRow build_source_row(const SourceState& s, const LocalUi& ui) {
  SourceRow row;
  row.slot = s.slot;
  row.title = source_label(s.slot);
  const bool screen = s.slot == SourceSlot::Screen;
  const auto idx = slot_i(s.slot);
  const string label = s.descriptor ? s.descriptor->label : string{};

  switch (s.status) {
    case SourceStatus::Disabled:
      row.name = screen                            ? "No screen or window"
                 : s.slot == SourceSlot::Camera      ? "No camera"
                 : s.slot == SourceSlot::SystemAudio ? "Not captured"
                                                     : "No microphone";
      row.status = {"Not selected", Tone::Neutral};
      break;
    case SourceStatus::Opening:
      row.name = screen ? "Waiting for you" : "Opening the device";
      row.status = {screen ? "Choosing\xE2\x80\xA6" : "Opening\xE2\x80\xA6", Tone::Warn};
      row.detail = screen ? "Pick a display or window in the desktop dialog." : "";
      break;
    case SourceStatus::Active: {
      row.active = true;
      row.name = label.empty() ? "Selected source" : label;
      if (screen) {
        const bool window = s.descriptor && s.descriptor->share_kind == ShareKind::Window;
        const bool display = s.descriptor && s.descriptor->share_kind == ShareKind::Display;
        if (display || window) row.title = display ? "Display" : "Window";
        row.status = {display ? "Sharing a display" : window ? "Sharing a window" : "Sharing",
                      Tone::Good};
      } else {
        row.status = {"Active", Tone::Good};
      }
      if (s.replacement_pending()) {
        row.detail = "Choosing a replacement. The current source stays active until it opens.";
        row.detail_tone = Tone::Warn;
      } else if (s.reason) {
        row.detail = s.reason->message.empty() ? "Replacement was cancelled." : s.reason->message;
        row.detail_tone = Tone::Warn;
      }
      break;
    }
    case SourceStatus::Unavailable:
      row.name = label.empty() ? "Source" : label;
      row.status = {screen                            ? "Sharing ended"
                    : s.slot == SourceSlot::Camera      ? "Camera disconnected"
                    : s.slot == SourceSlot::SystemAudio ? "Output disconnected"
                                                        : "Microphone disconnected",
                    Tone::Bad};
      row.detail = s.reason && !s.reason->message.empty() ? s.reason->message : "Select it again.";
      row.detail_tone = Tone::Bad;
      break;
    case SourceStatus::Failed: {
      row.name = screen ? "No screen or window" : "Device not opened";
      const auto kind = s.reason ? s.reason->kind : ErrorKind::Internal;
      row.status = {kind == ErrorKind::PermissionDenied ? "Permission denied"
                    : kind == ErrorKind::Cancelled      ? "Selection cancelled"
                                                        : "Could not open",
                    kind == ErrorKind::Cancelled ? Tone::Warn : Tone::Bad};
      row.detail = s.reason && !s.reason->message.empty() ? s.reason->message : "Try again.";
      row.detail_tone = row.status.tone;
      break;
    }
  }

  switch (s.status) {
    case SourceStatus::Active:
      row.choose.label = "Replace\xE2\x80\xA6";
      break;
    case SourceStatus::Opening:
      row.choose.label = screen ? "Choose again\xE2\x80\xA6" : "Choose\xE2\x80\xA6";
      break;
    default:
      row.choose.label = screen ? "Share screen or window\xE2\x80\xA6" : "Choose\xE2\x80\xA6";
  }
  row.choose.pending = ui.pending.select[idx];
  row.remove.label = (s.status == SourceStatus::Opening) ? "Cancel" : "Remove";
  row.remove.enabled = s.status != SourceStatus::Disabled;
  row.remove.pending = ui.pending.remove[idx];
  return row;
}

// Why a source has no picture, for the placeholder drawn in its layer box.
string source_note(const SourceState& s) {
  switch (s.status) {
    case SourceStatus::Disabled: return "Not selected";
    case SourceStatus::Opening:
      return s.slot == SourceSlot::Screen ? "Choosing\xE2\x80\xA6" : "Opening\xE2\x80\xA6";
    case SourceStatus::Active: return "";
    case SourceStatus::Unavailable:
      return s.slot == SourceSlot::Screen ? "Sharing ended" : "Disconnected";
    case SourceStatus::Failed: return "Could not open";
  }
  return {};
}

// The layers of a canvas of the active scene, bottom first, with the geometry
// being edited laid over the confirmed one.
std::array<Layer, 2> shown_layers(const Snapshot& snap, const LocalUi& ui, CanvasId canvas) {
  const Scene* scene = snap.scene.active_scene();
  auto layers = scene ? scene->canvas(canvas).layers
                      : preset_canvas(snap.scene.layout, canvas).layers;
  if (ui.layer_edit && scene && ui.layer_edit->scene == scene->id &&
      ui.layer_edit->canvas == canvas) {
    for (auto& layer : layers) {
      if (layer.slot == ui.layer_edit->slot) layer.rect = ui.layer_edit->rect;
    }
  }
  return layers;
}

string empty_title_for(const Snapshot& snap, bool wants_screen, bool wants_camera) {
  const auto& screen = snap.source(SourceSlot::Screen);
  const auto& camera = snap.source(SourceSlot::Camera);
  if (!wants_screen && !wants_camera) return "Both layers are hidden";
  if (wants_screen && screen.status == SourceStatus::Unavailable) return "Screen sharing ended";
  if (!wants_screen && camera.status == SourceStatus::Unavailable) return "Camera disconnected";
  if (wants_screen && screen.status == SourceStatus::Opening) return "Waiting for your selection";
  if (!wants_screen) return "No camera in the scene";
  return "Nothing to show yet";
}

string empty_detail_for(const string& title) {
  if (title == "Both layers are hidden") return "Show a layer under Sources.";
  if (title == "Screen sharing ended") return "Choose a display or window under Sources.";
  if (title == "Camera disconnected") return "Choose a camera under Sources.";
  if (title == "Waiting for your selection") return "Pick it in the desktop dialog.";
  if (title == "No camera in the scene") return "Choose a camera under Sources.";
  return "Share a screen or window in Sources.";
}

void build_canvases(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const auto selected = selected_layer(snap, ui);
  const Scene* scene = snap.scene.active_scene();
  for (const CanvasId id : kAllCanvases) {
    auto& c = v.canvases[canvas_index(id)];
    c.id = id;
    c.title = canvas_label(id);
    c.editing = ui.canvas == id;
    const auto layers = shown_layers(snap, ui, id);
    for (std::size_t i = 0; i < layers.size(); ++i) {
      auto& out = c.layers[i];
      const auto& source = snap.source(layers[i].slot);
      out.slot = layers[i].slot;
      out.name = source_label(out.slot);
      out.rect = layers[i].rect;
      out.visible = layers[i].visible;
      out.selected = c.editing && !selected_overlay(snap, ui) && out.slot == selected;
      out.source_active = source.status == SourceStatus::Active;
      out.note = source_note(source);
      const bool editing_this = ui.layer_edit && scene && ui.layer_edit->scene == scene->id &&
                                ui.layer_edit->canvas == id && !ui.layer_edit->overlay &&
                                ui.layer_edit->slot == out.slot;
      out.pending = editing_this || (c.editing && ui.pending.layer_toggle[slot_i(out.slot)]);
    }

    if (scene) {
      for (const auto& o : scene->overlays) {
        const auto& box = o.box(id);
        OverlayView out{o.id, overlay_name(o), box.rect, box.visible,
                        c.editing && selected_overlay(snap, ui) == o.id,
                        c.editing && ui.pending.overlay_toggle == o.id};
        if (ui.layer_edit && ui.layer_edit->scene == scene->id && ui.layer_edit->canvas == id &&
            ui.layer_edit->overlay == o.id) {
          out.rect = ui.layer_edit->rect;
          out.pending = true;
        }
        c.overlays.push_back(std::move(out));
      }
    }

    const bool screen_shown = c.layers[0].slot == SourceSlot::Screen ? c.layers[0].visible
                                                                     : c.layers[1].visible;
    const bool camera_shown = c.layers[0].slot == SourceSlot::Camera ? c.layers[0].visible
                                                                     : c.layers[1].visible;
    const auto vis = scene_visibility(snap, id);
    c.has_video = vis.any();
    if (vis.screen && vis.camera) {
      c.caption = c.layers[1].slot == SourceSlot::Camera
                      ? "Viewers see the screen with the camera on top"
                      : "Viewers see the camera with the screen on top";
    } else if (vis.screen) {
      c.caption = camera_shown ? "Viewers see the screen (camera unavailable)"
                               : "Viewers see the screen";
    } else if (vis.camera) {
      c.caption = screen_shown ? "Viewers see the camera (screen unavailable)"
                               : "Viewers see the camera";
    } else {
      c.caption = "Viewers see nothing yet";
      c.empty_title = empty_title_for(snap, screen_shown, camera_shown);
      c.empty_detail = empty_detail_for(c.empty_title);
    }

    if (id == CanvasId::Horizontal && snap.recording.phase == RecordingPhase::Recording) {
      c.uses.push_back({"REC", Tone::Bad});
    }
    const bool live = std::any_of(snap.destinations.begin(), snap.destinations.end(),
                                  [&](const DestinationState& d) {
                                    return d.canvas == id && d.phase == StreamPhase::Live;
                                  });
    if (live) c.uses.push_back({"LIVE", Tone::Bad});
  }
}

string percent_of(float fraction) {
  return std::to_string(static_cast<int>(std::lround(fraction * 100.0f))) + "%";
}

void build_layer_panel(const LocalUi& ui, StudioView& v) {
  const auto& c = v.canvases[canvas_index(ui.canvas)];
  auto& panel = v.layers;
  panel.canvas = ui.canvas;
  for (std::size_t i = 0; i < c.layers.size(); ++i) {
    const auto& layer = c.layers[c.layers.size() - 1 - i];  // top first
    auto& row = panel.rows[i];
    row.slot = layer.slot;
    row.name = layer.name;
    row.selected = layer.selected;
    row.toggle = {layer.visible ? "On" : "Off", true, ui.pending.layer_toggle[slot_i(layer.slot)],
                  layer.visible, layer.visible ? Tone::Accent : Tone::Neutral};
    row.raises = i != 0;
    row.swap = {row.raises ? "\xE2\x86\x91" : "\xE2\x86\x93", true, ui.pending.layer_order, false,
                Tone::Neutral};
    if (layer.selected) {
      panel.position = "At " + percent_of(layer.rect.x) + ", " + percent_of(layer.rect.y);
      panel.size = "Size " + percent_of(layer.rect.width) + " \xC3\x97 " + percent_of(layer.rect.height);
      panel.fill = {"Fill canvas", layer.rect != LayerRect{}, false, false, Tone::Neutral};
    }
  }
  for (const auto& o : c.overlays) {
    if (!o.selected) continue;
    panel.position = "At " + percent_of(o.rect.x) + ", " + percent_of(o.rect.y);
    panel.size = "Size " + percent_of(o.rect.width) + " \xC3\x97 " + percent_of(o.rect.height);
    panel.fill = {"Fill canvas", o.rect != LayerRect{}, false, false, Tone::Neutral};
  }
}

void build_overlays(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  auto& panel = v.overlays;
  const auto& c = v.canvases[canvas_index(ui.canvas)];
  for (auto it = c.overlays.rbegin(); it != c.overlays.rend(); ++it) {  // top first
    panel.rows.push_back(
        {it->id, it->name, it->selected,
         {it->visible ? "On" : "Off", true, ui.pending.overlay_toggle == it->id, it->visible,
          it->visible ? Tone::Accent : Tone::Neutral},
         {"Edit", true, false, false, Tone::Neutral}});
  }
  panel.anchor = panel.rows.empty() ? 0 : std::min(ui.overlay_anchor, panel.rows.size() - 1);
  panel.empty_text = "Add text or a logo to your scene.";
  const Scene* scene = snap.scene.active_scene();
  const bool room = scene && scene->overlays.size() < kMaxOverlays;
  panel.add_text = {"+ Text", room, ui.pending.overlay_list, false, Tone::Neutral};
  panel.add_image = {"+ Image", room, ui.pending.overlay_list, false, Tone::Neutral};
}

void build_overlay_editor(const LocalUi& ui, StudioView& v) {
  if (!ui.overlay_editor) return;
  const OverlayEditor& e = *ui.overlay_editor;
  const bool text = e.kind == OverlayKind::Text;
  OverlayEditorView out;
  out.title = string(e.id ? "Edit " : "New ") + (text ? "text" : "image");
  out.kind = e.kind;
  const bool typed = text || ui.typed_location;
  out.content = {text ? "Text" : "Image file (PNG or JPEG)", e.content.text,
                 text ? "Starting soon" : (typed ? "/path/to/logo.png" : "Nothing chosen"),
                 e.content.cursor, typed};
  out.color = e.color;
  out.backdrop = e.backdrop;
  if (!text && ui.can_choose_image) {
    out.browse = Button{"Browse\xE2\x80\xA6", !ui.choosing_image, ui.choosing_image, false,
                        Tone::Neutral};
  }
  out.hint = !e.error.empty() ? e.error
             : text           ? "One line, sized to fill its box on the picture."
                              : "A copy is kept, so the original can move.";
  out.save = {"Save", e.content.text.find_first_not_of(' ') != string::npos, false, false,
              Tone::Accent};
  out.cancel = {"Cancel", true, false, false, Tone::Neutral};
  if (e.id) out.remove = Button{"Remove", true, false, false, Tone::Bad};
  v.overlay_editor = std::move(out);
}

void build_scenes(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  auto& s = v.scenes;
  for (const auto& scene : snap.scene.scenes) {
    const bool active = scene.id == snap.scene.active;
    s.rows.push_back({scene.id, scene.name, active, ui.pending.scene == scene.id && !active});
  }
  s.anchor = s.rows.empty() ? 0 : std::min(ui.scene_anchor, s.rows.size() - 1);
  const bool busy = ui.pending.scene_list;
  s.undo = {"Undo", snap.scene.can_undo && !busy};
  s.redo = {"Redo", snap.scene.can_redo && !busy};
  const bool any = !s.rows.empty();
  s.create = {"New", true, busy, false, Tone::Neutral};
  s.duplicate = {"Duplicate", any, busy, false, Tone::Neutral};
  s.rename = {"Rename", any, busy, false, Tone::Neutral};
  s.remove = {"Remove", s.rows.size() > 1, busy, false, Tone::Neutral};
}

void build_layouts(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  constexpr std::array<Layout, 3> order{Layout::ScreenOnly, Layout::CameraOnly,
                                        Layout::ScreenWithCameraOverlay};
  const Scene* scene = snap.scene.active_scene();
  for (std::size_t i = 0; i < order.size(); ++i) {
    v.layouts[i].layout = order[i];
    v.layouts[i].label = layout_label(order[i]);
    // A preset is only "selected" while the layers still are that preset.
    bool matches = snap.scene.layout == order[i];
    if (scene) {
      matches = std::all_of(kAllCanvases.begin(), kAllCanvases.end(), [&](CanvasId c) {
        return scene->canvas(c) == preset_canvas(order[i], c);
      });
    }
    v.layouts[i].selected = matches;
    v.layouts[i].pending = ui.pending.layout == order[i] && !matches;
  }
}

AudioStripView build_audio_strip(const Snapshot& snap, const LocalUi& ui, SourceSlot slot) {
  const bool mic = slot == SourceSlot::Microphone;
  const MicSettings& settings = mic ? snap.scene.mic : snap.scene.system_audio;
  const auto& s = snap.source(slot);
  const bool mine = ui.gain_slot == slot;
  AudioStripView v;
  v.device = build_source_row(s, ui);
  v.gain = mine ? ui.gain_drag.value_or(settings.gain) : settings.gain;
  v.gain_pending = mine && (ui.gain_drag.has_value() || ui.pending.gain);
  v.gain_text = percent(v.gain);
  if (mic) {
    const bool on = settings.noise_suppression;
    const bool failed = on && ui.usage.mic_filter_failed;
    v.denoise = {failed ? "Mic filter failed" : on ? "Mic filter on" : "Mic filter off",
                 true, ui.pending.denoise, on, failed ? Tone::Bad : Tone::Neutral};
  }
  v.muted = settings.muted;
  v.mute.label = v.muted ? "Unmute" : "Mute";
  v.mute.active = v.muted;
  v.mute.tone = v.muted ? Tone::Bad : Tone::Neutral;
  v.mute.pending = mic ? ui.pending.mute : ui.pending.system_mute;
  v.level = mic ? ui.mic_level : ui.system_level;
  v.meter_live = s.status == SourceStatus::Active && !v.muted;
  return v;
}

void build_location(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  v.location.label = "Save to";
  v.location.text = ui.location.text;
  v.location.cursor = std::min(ui.location.cursor, v.location.text.size());
  v.location.placeholder = ui.typed_location ? "/path/to/folder" : "No folder chosen";
  v.location.enabled = ui.typed_location && !recording_busy(snap.recording.phase) &&
                       !ui.choosing_recording_folder && !ui.recovering;
}

void build_recording(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const auto& r = snap.recording;
  auto& o = v.recording;
  o.title = "Recording";
  o.action.label = "Start recording";
  switch (r.phase) {
    case RecordingPhase::Idle:
      o.status = {"Ready", Tone::Neutral};
      break;
    case RecordingPhase::Starting:
      o.status = {"Starting\xE2\x80\xA6", Tone::Warn};
      o.action = {"Stop recording", true, true, false, Tone::Bad};
      break;
    case RecordingPhase::Recording:
      o.status = {"Recording", Tone::Bad};
      o.elapsed = format_elapsed(ui.now - r.since);
      o.action = {"Stop recording", true, false, true, Tone::Bad};
      if (r.session && ui.low_space_session == r.session) {
        o.detail = "Low disk space: 512 MiB or less left. Recording stops at 64 MiB.";
        o.detail_tone = Tone::Warn;
      }
      break;
    case RecordingPhase::Finalizing:
      o.status = {"Finalizing\xE2\x80\xA6", Tone::Warn};
      o.action = {"Finalizing\xE2\x80\xA6", false, true, false, Tone::Neutral};
      o.detail = "Writing the file. It is not saved until this finishes.";
      break;
    case RecordingPhase::Saved:
      o.status = {"Saved", Tone::Good};
      o.detail = r.saved_path ? "Saved to " + r.saved_path->string() : "Saved.";
      o.detail_tone = Tone::Good;
      break;
    case RecordingPhase::Failed:
      o.status = {"Failed", Tone::Bad};
      o.action.label = "Try again";
      o.detail = r.reason && !r.reason->message.empty() ? r.reason->message : "Recording failed.";
      if (r.partial_path) {
        o.detail += " A partial file was left at " + r.partial_path->string() +
                    ". It is not a complete recording.";
      }
      o.detail_tone = Tone::Bad;
      break;
  }
  if (ui.pending.recording_start && (r.phase != RecordingPhase::Starting)) {
    o.action.pending = true;
    o.action.enabled = false;
  }
  if (ui.pending.recording_stop) {
    o.action.pending = true;
    o.action.enabled = false;
  }
  if (!recording_busy(r.phase)) {
    if (!scene_visibility(snap).any()) {
      o.hint = "Select a video source first";
    } else if (ui.location.text.empty() && r.location.empty()) {
      o.hint = ui.can_choose_recording_folder ? "Choose a folder to save into" : "Enter a folder to save into";
    }
  }
  if (!o.hint.empty()) o.action.enabled = false;
  if (ui.can_choose_recording_folder) {
    o.choose_folder = Button{"Browse…", !recording_busy(r.phase) && !ui.choosing_recording_folder && !ui.recovering,
                             ui.choosing_recording_folder, false, Tone::Neutral};
    if (ui.choosing_recording_folder) o.action.enabled = false;
  }
  o.show_open_folder = ui.can_open_folder && (r.saved_path || r.partial_path);
  if (ui.can_recover && !recording_busy(r.phase) && !ui.pending.recording_start) {
    o.recover = Button{"Recover…", !ui.choosing_recording_folder && !ui.recovering &&
                                      !ui.location.text.empty(), ui.recovering, false, Tone::Neutral};
    if (ui.recovering) {
      o.action.enabled = false;
      o.show_open_folder = false;
      o.status = {"Recovering", Tone::Accent};
      o.detail = "Recovering to a new MKV in the save folder…";
      o.detail_tone = Tone::Neutral;
    } else if (!ui.recovery_error.empty()) {
      o.status = {"Recovery failed", Tone::Bad};
      o.detail = ui.recovery_error;
      o.detail_tone = Tone::Bad;
      o.show_open_folder = false;
    } else if (!ui.recovered_path.empty()) {
      o.status = {"Recovered", Tone::Good};
      o.detail = "Recovered to " + ui.recovered_path.string();
      o.detail_tone = Tone::Good;
      o.show_open_folder = ui.can_open_folder;
    }
  }
  o.open_folder = {"Open folder", true, false, false, Tone::Neutral};
}

// Use the public host, never a user-provided name or URL path, to choose a mark.
ServiceIcon service_icon(string host) {
  if (const auto colon = host.find(':'); colon != string::npos) host.resize(colon);
  std::transform(host.begin(), host.end(), host.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const auto matches = [&](const string& domain) {
    return host == domain || host.ends_with("." + domain);
  };
  if (matches("youtube.com")) return ServiceIcon::YouTube;
  if (matches("twitch.tv") || matches("global-contribute.live-video.net")) return ServiceIcon::Twitch;
  if (matches("facebook.com")) return ServiceIcon::Facebook;
  if (matches("tiktok.com") || matches("tiktokcdn.com")) return ServiceIcon::TikTok;
  if (matches("kick.com")) return ServiceIcon::Kick;
  if (matches("instagram.com")) return ServiceIcon::Instagram;
  return ServiceIcon::Custom;
}

DestinationRow build_destination_row(const Snapshot& snap, const DestinationState& d,
                                     const LocalUi& ui) {
  DestinationRow row;
  row.id = d.id;
  row.name = d.name;
  const bool pending = contains(ui.pending.destinations, d.id.value);
  switch (d.phase) {
    case StreamPhase::Idle:
      if (!d.enabled) row.status = {"Off", Tone::Neutral};
      else if (!d.destination.key_set) row.status = {"No key", Tone::Warn};
      else if (snap.broadcasting) row.status = {"Waiting…", Tone::Warn};
      else row.status = {"Ready", Tone::Neutral};
      break;
    case StreamPhase::Connecting: row.status = {"Connecting\xE2\x80\xA6", Tone::Warn}; break;
    case StreamPhase::Live:
      row.status = {"Live", Tone::Bad};
      row.elapsed = format_elapsed(ui.now - d.since);
      break;
    case StreamPhase::Stopping: row.status = {"Stopping\xE2\x80\xA6", Tone::Warn}; break;
    case StreamPhase::Reconnecting:
      row.status = {"Reconnecting\xE2\x80\xA6", Tone::Warn};
      row.detail = d.reason && !d.reason->message.empty() ? d.reason->message
                                                          : "The connection was lost.";
      row.detail_tone = Tone::Warn;
      break;
    case StreamPhase::Failed:
      row.status = {"Failed", Tone::Bad};
      row.detail = d.reason && !d.reason->message.empty() ? d.reason->message
                                                          : "The stream failed.";
      row.detail_tone = Tone::Bad;
      break;
  }
  row.canvas = d.canvas;
  const auto server = public_endpoint(d.destination.endpoint);
  row.service = service_icon(server);
  row.target = string(d.canvas == CanvasId::Horizontal ? "16:9" : "9:16") + " \xC2\xB7 " +
               server;
  if (!d.destination.key_set) row.target += " \xC2\xB7 no key";
  row.toggle = {d.enabled ? "On" : "Off", true, pending, d.enabled,
                d.enabled ? Tone::Accent : Tone::Neutral};
  row.edit = {"Edit", !d.busy(), false, false, Tone::Neutral};
  if (d.phase == StreamPhase::Failed && d.enabled && snap.broadcasting) {
    row.retry = Button{"Retry", true, pending, false, Tone::Neutral};
  }
  return row;
}

struct DestinationCounts {
  std::size_t enabled = 0, live = 0, connecting = 0, reconnecting = 0, stopping = 0, failed = 0;
};

DestinationCounts count_destinations(const Snapshot& snap) {
  DestinationCounts n;
  for (const auto& d : snap.destinations) {
    n.enabled += d.enabled;
    n.live += d.phase == StreamPhase::Live;
    n.connecting += d.phase == StreamPhase::Connecting;
    n.reconnecting += d.phase == StreamPhase::Reconnecting;
    n.stopping += d.phase == StreamPhase::Stopping;
    n.failed += d.phase == StreamPhase::Failed;
  }
  return n;
}

bool youtube_signed_in(const LocalUi& ui) {
  return ui.accounts &&
         ui.accounts->account(Platform::YouTube).sign_in == SignInState::SignedIn;
}

void build_broadcast(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  auto& b = v.broadcast;
  for (const auto& d : snap.destinations) b.rows.push_back(build_destination_row(snap, d, ui));
  b.anchor = b.rows.empty() ? 0 : std::min(ui.destination_anchor, b.rows.size() - 1);
  b.empty_text = "Connect a platform or a custom RTMP server.";
  b.add = {"Add destination", true, ui.pending.destination_add, false, Tone::Neutral};

  const auto n = count_destinations(snap);
  if (snap.broadcasting) {
    const string of = std::to_string(n.live) + " of " + std::to_string(n.enabled) + " live";
    if (n.live > 0) {
      b.status = {of, n.live == n.enabled ? Tone::Bad : Tone::Warn};
    } else if (n.reconnecting > 0) {
      b.status = {"Reconnecting\xE2\x80\xA6", Tone::Warn};
    } else if (n.connecting + n.stopping > 0) {
      b.status = {"Connecting\xE2\x80\xA6", Tone::Warn};
    } else {
      b.status = {n.failed > 0 ? "Failed" : "No destination on", Tone::Bad};
    }
    b.action = {"Stop broadcast", true, ui.pending.broadcast, true, Tone::Bad};
  } else {
    b.status = n.stopping > 0   ? Badge{"Stopping\xE2\x80\xA6", Tone::Warn}
               : n.failed > 0   ? Badge{"Failed", Tone::Bad}
                                : Badge{"Not live", Tone::Neutral};
    b.action = {"Start broadcast", true, ui.pending.broadcast, false, Tone::Neutral};
    if (snap.destinations.empty()) {
      b.hint = "Add a destination to go live";
      b.action.enabled = false;
    } else if (n.enabled == 0) {
      b.hint = "Turn on at least one destination";
      b.action.enabled = false;
    } else if (std::none_of(snap.destinations.begin(), snap.destinations.end(),
                            [&](const DestinationState& d) {
                              return d.enabled && scene_visibility(snap, d.canvas).any();
                            })) {
      b.hint = "Select a video source first";
    } else if (const auto* youtube = youtube_destination(snap);
               youtube && youtube->enabled && youtube_signed_in(ui)) {
      const auto who = ui.accounts->account(Platform::YouTube).next_broadcast.visibility;
      b.hint = std::string("YouTube goes live as ") +
               (who == Visibility::Public     ? "public"
                : who == Visibility::Unlisted ? "unlisted"
                                              : "private");
    }
  }
  if (ui.pending.broadcast) b.action.enabled = false;
  if (ui.preparing_live) {
    b.hint = "Setting up your YouTube broadcast\xE2\x80\xA6";
    if (!snap.broadcasting) b.action = {"Cancel", true, true, false, Tone::Neutral};
  }
}

string usage_line(const UsageStats& usage) {
  string out;
  const auto add = [&out](const string& part) {
    if (!out.empty()) out += "  \xE2\x80\xA2  ";
    out += part;
  };
  // One decimal, so the text holds still while the rate barely moves.
  const auto rate = [](std::uint32_t kbps) {
    const auto tenths = (kbps + 50) / 100;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
  };
  if (usage.cpu_percent) add("CPU " + std::to_string(*usage.cpu_percent) + "%");
  if (usage.gpu_percent) add("GPU " + std::to_string(*usage.gpu_percent) + "%");
  const auto& horizontal = usage.kbps[canvas_index(CanvasId::Horizontal)];
  const auto& vertical = usage.kbps[canvas_index(CanvasId::Vertical)];
  if (horizontal && vertical) {
    add("H " + rate(*horizontal) + " / V " + rate(*vertical) + " Mbps");
  } else if (horizontal) {
    add(rate(*horizontal) + " Mbps");
  } else if (vertical) {
    add("V " + rate(*vertical) + " Mbps");
  }
  return out;
}

void build_session(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const auto n = count_destinations(snap);
  const bool rec = snap.recording.phase == RecordingPhase::Recording;
  const bool live = n.live > 0;
  const bool failed = snap.recording.phase == RecordingPhase::Failed || n.failed > 0;
  const bool transitioning = snap.recording.phase == RecordingPhase::Starting ||
                             snap.recording.phase == RecordingPhase::Finalizing ||
                             n.connecting + n.stopping > 0;
  const bool any_video = scene_visibility(snap, CanvasId::Horizontal).any() ||
                         scene_visibility(snap, CanvasId::Vertical).any();
  string text;
  Tone tone = Tone::Neutral;
  if (live && rec) {
    text = "Live and recording";
    tone = Tone::Bad;
  } else if (live) {
    text = "Live";
    tone = Tone::Bad;
  } else if (rec) {
    text = "Recording";
    tone = Tone::Bad;
  } else if (n.reconnecting > 0) {
    text = "Reconnecting\xE2\x80\xA6";
    tone = Tone::Warn;
  } else if (transitioning) {
    text = "Working\xE2\x80\xA6";
    tone = Tone::Warn;
  } else if (any_video) {
    text = "Previewing";
    tone = Tone::Good;
  } else {
    text = "Idle";
  }
  if (n.reconnecting > 0 && (live || rec)) text += "  \xE2\x80\xA2  Reconnecting";
  if (failed) {
    text += "  \xE2\x80\xA2  Needs attention";
    if (!live && !rec && !transitioning) tone = Tone::Bad;
  }
  v.session = {text, tone};
  if (ui.preview_drops > 0) {
    v.session_detail = "Preview skipped " + std::to_string(ui.preview_drops) + " frames";
  }
  v.usage = usage_line(ui.usage);
}

FieldView field_view(string label, const FieldState& state, string placeholder) {
  FieldView f;
  f.label = std::move(label);
  f.text = state.text;
  f.cursor = std::min(state.cursor, state.text.size());
  f.placeholder = std::move(placeholder);
  return f;
}

void build_prompt(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.prompt) return;
  const auto& p = *ui.prompt;
  const Scene* subject = snap.scene.find(p.scene);
  const string name = subject ? subject->name : string{};
  PromptView out;
  out.cancel = {"Cancel", true, false, false, Tone::Neutral};
  out.confirm = {"Save", true, false, false, Tone::Neutral};
  switch (p.kind) {
    case ScenePrompt::Kind::New:
      out.title = "New scene";
      out.body = "It starts with the screen filling both canvases.";
      out.confirm.label = "Create";
      break;
    case ScenePrompt::Kind::Duplicate:
      out.title = "Duplicate scene";
      out.body = "A copy of \xE2\x80\x9C" + name + "\xE2\x80\x9D with the same layers.";
      out.confirm.label = "Duplicate";
      break;
    case ScenePrompt::Kind::Rename:
      out.title = "Rename scene";
      break;
    case ScenePrompt::Kind::Remove:
      out.title = "Remove scene?";
      out.body = "\xE2\x80\x9C" + name + "\xE2\x80\x9D and its layers on both canvases are deleted.";
      if (p.scene == snap.scene.active && !snap.outputs_idle()) {
        out.body += " Viewers switch to another scene.";
      }
      out.confirm = {"Remove", true, false, false, Tone::Bad};
      out.destructive = true;
      break;
  }
  if (p.kind != ScenePrompt::Kind::Remove) {
    out.field = field_view("Name", p.name, default_scene_name(snap, p));
  }
  v.prompt = std::move(out);
}

// Neither output may change format in the middle of a file or a stream.
bool video_locked(const Snapshot& snap) {
  return recording_busy(snap.recording.phase) || snap.broadcasting ||
         std::any_of(snap.destinations.begin(), snap.destinations.end(),
                     [](const DestinationState& d) { return d.busy(); });
}

string size_label(CanvasId canvas, Resolution resolution) {
  const auto size = canvas_size(canvas, resolution);
  return std::to_string(size.width) + "\xC3\x97" + std::to_string(size.height);
}

string megabits(std::uint32_t kbps) {
  string out = std::to_string(kbps / 1000);
  if (const auto tenths = kbps % 1000 / 100) out += "." + std::to_string(tenths);
  return out;
}

void build_video(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const auto& video = snap.video;
  v.video.summary = string(to_string(video.resolution)) + " \xC2\xB7 " +
                    std::to_string(video.fps) + " fps \xC2\xB7 " +
                    megabits(video_bitrate_kbps(video)) + " Mbps" +
                    (video.bitrate_kbps == 0 ? " (auto)" : "");
  v.video.change = {"Change\xE2\x80\xA6", true, false, false, Tone::Neutral};
  if (!ui.video_dialog) return;
  VideoDialogView d;
  d.settings = video;
  d.locked = video_locked(snap);
  if (d.locked) {
    d.hint = "Stop recording and broadcasting to change these.";
  } else if (video.fps > 30) {
    d.hint = "60 fps uses more CPU. Active shares follow the new rate if the source supports it.";
  } else if (video.resolution == Resolution::P1080) {
    d.hint = "1080p needs more CPU and upload speed than 720p.";
  } else {
    d.hint = "Used for recording and broadcasting, on both canvases.";
  }
  d.done = {"Done", true, false, false, Tone::Neutral};
  v.video_dialog = std::move(d);
}

void build_editor(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.editor) return;
  const auto& e = *ui.editor;
  const DestinationState* existing = e.id ? snap.destination(e.id) : nullptr;
  EditorView out;
  out.title = existing ? "Edit destination" : "Add destination";
  out.name = field_view("Name", e.name,
                        existing ? existing->name : default_destination_name(snap));
  out.endpoint = field_view("Server URL", e.endpoint, "rtmps://live.example.com/app");
  const bool stored = existing && existing->destination.key_set;
  out.key = field_view("Stream key", e.key,
                       stored ? "Key stored \xE2\x80\x94 type to replace it" : "Paste or type the key");
  // Never the key itself: one bullet per typed code point.
  const string bullet = "\xE2\x80\xA2";
  out.key.text.clear();
  for (std::size_t n = utf8_length(e.key.text); n > 0; --n) out.key.text += bullet;
  out.key.cursor = utf8_length(std::string_view(e.key.text).substr(
                       0, std::min(e.key.cursor, e.key.text.size()))) *
                   bullet.size();
  out.canvas = e.canvas;
  for (const CanvasId c : kAllCanvases) {
    out.canvas_sizes[canvas_index(c)] = size_label(c, snap.video.resolution);
  }
  for (std::size_t i = 1; i < kStreamServices.size(); ++i) {
    if (e.endpoint.text == kStreamServices[i].endpoint) out.service = i;
  }
  const auto starts = [&](std::string_view prefix) {
    return std::string_view(e.endpoint.text).starts_with(prefix);
  };
  if (!e.endpoint.text.empty() && !starts("rtmp://") && !starts("rtmps://")) {
    out.hint = "The server URL must start with rtmp:// or rtmps://";
  } else if (snap.broadcasting && (!existing || existing->enabled)) {
    out.hint = "The broadcast is running: it connects as soon as you save.";
  } else {
    out.hint = ui.keys_saved ? "The key is kept in your keyring, hidden, and never logged."
                             : "The key stays hidden and is not written to logs.";
  }
  out.save = {existing ? "Save" : "Add", true, false, false, Tone::Neutral};
  out.cancel = {"Cancel", true, false, false, Tone::Neutral};
  if (existing) out.remove = Button{"Remove", !existing->busy(), false, false, Tone::Bad};
  v.editor = std::move(out);
}

void build_chat(const LocalUi& ui, StudioView& v) {
  if (!ui.accounts) return;
  ChatView out;
  out.open = ui.chat_tab;
  bool signed_in = false, reading = false;
  for (const auto p : kPlatforms) {
    const AccountState& a = ui.accounts->account(p);
    auto& row = out.accounts[platform_index(p)];
    row.platform = p;
    const bool in = a.sign_in == SignInState::SignedIn;
    signed_in = signed_in || in;
    reading = reading || a.chat != ChatLink::Off;
    if (!in) {
      row.note = "Not signed in";
    } else if (a.chat == ChatLink::Connected) {
      row.note = "Connected";
      row.tone = Tone::Good;
    } else if (!a.chat_note.empty()) {
      row.note = a.chat_note;
      row.tone = Tone::Warn;
    } else {
      row.note = a.chat == ChatLink::Connecting ? "Connecting\xE2\x80\xA6" : a.user_name;
    }
    row.toggle = {a.chat == ChatLink::Off ? "Off" : "On", in, false, a.chat != ChatLink::Off,
                  a.chat == ChatLink::Off ? Tone::Neutral : Tone::Accent};
  }
  for (const auto& m : ui.accounts->chat) {
    out.lines.push_back({m.platform, m.author, m.text, m.highlighted});
  }
  out.empty_text = !signed_in ? "Sign in to Twitch or YouTube to read your chat here."
                   : !reading ? "Turn a chat on to read it here."
                              : "No messages yet.";
  out.manage = {"Accounts and title\xE2\x80\xA6", true, false, false, Tone::Neutral};
  v.chat = std::move(out);
}

void build_accounts_dialog(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.accounts || !ui.accounts_dialog) return;
  const AccountsDialog& d = *ui.accounts_dialog;
  const AccountState& a = ui.accounts->account(d.platform);
  const bool twitch = d.platform == Platform::Twitch;
  AccountsView out;
  out.platform = d.platform;
  out.state = a.sign_in;
  out.close = {"Close", true, false, false, Tone::Neutral};
  switch (a.sign_in) {
    case SignInState::SignedOut: {
      out.status = "Not signed in";
      out.client_id = field_view("Client ID of your application", d.client_id, "Paste it here");
      bool ready = !d.client_id.text.empty();
      if (!twitch) {
        out.client_secret = field_view(
            "Client secret", d.client_secret,
            a.has_client_secret ? "Stored \xE2\x80\x94 type to replace it" : "Paste it here");
        // Like a stream key: one bullet per typed code point.
        const string bullet = "\xE2\x80\xA2";
        out.client_secret->text.clear();
        for (std::size_t n = utf8_length(d.client_secret.text); n > 0; --n) {
          out.client_secret->text += bullet;
        }
        out.client_secret->cursor =
            utf8_length(std::string_view(d.client_secret.text)
                            .substr(0, std::min(d.client_secret.cursor, d.client_secret.text.size()))) *
            bullet.size();
        ready = ready && (a.has_client_secret || !d.client_secret.text.empty());
      }
      out.hint = !a.error.empty() ? a.error
                 : twitch ? "Register an application at dev.twitch.tv/console with client type "
                            "Public, then paste its Client ID."
                          : "In Google Cloud, enable the YouTube Data API and create an OAuth "
                            "client for TVs and limited input devices.";
      if (!a.error.empty()) out.hint_tone = Tone::Warn;
      out.primary = Button{twitch ? "Sign in" : "Sign in with Google", ready, false, false,
                           Tone::Accent};
      out.primary_action = Action::SignIn;
      break;
    }
    case SignInState::Starting:
      out.status = "Contacting " + string(platform_name(d.platform)) + "\xE2\x80\xA6";
      out.secondary = Button{"Cancel", true, false, false, Tone::Neutral};
      out.secondary_action = Action::CancelSignIn;
      break;
    case SignInState::WaitingForUser:
      out.status = "Waiting for you";
      out.status_tone = Tone::Accent;
      out.code = a.user_code;
      out.url = a.verification_url;
      out.hint = "Open the page in a browser, sign in and enter the code.";
      if (ui.can_open_uri) {
        out.primary = Button{"Open page", true, false, false, Tone::Accent};
        out.primary_action = Action::OpenVerification;
      }
      out.secondary = Button{"Cancel", true, false, false, Tone::Neutral};
      out.secondary_action = Action::CancelSignIn;
      break;
    case SignInState::SignedIn:
      out.status = "Signed in as " + a.user_name;
      out.status_tone = Tone::Good;
      out.title = field_view("Stream title", d.title, "What are you doing today?");
      if (twitch) out.category = field_view("Category", d.category, "Leave empty to keep it");
      out.hint = a.info_note;
      out.hint_tone = a.info_failed ? Tone::Warn : Tone::Neutral;
      if (!twitch) {
        out.visibility = a.next_broadcast.visibility;
        if (!youtube_destination(snap)) {
          const bool busy = a.live == LiveSetup::Preparing;
          out.add_destination =
              Button{"Add YouTube destination", !busy, busy, false, Tone::Neutral};
        }
      }
      out.primary = Button{"Update", !d.title.text.empty() && !a.info_busy, a.info_busy, false,
                           Tone::Accent};
      out.primary_action = Action::UpdateStreamInfo;
      out.secondary = Button{"Sign out", true, false, false, Tone::Neutral};
      out.secondary_action = Action::SignOut;
      break;
  }
  v.accounts_dialog = std::move(out);
}

void build_menu(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.menu) return;
  const auto slot = *ui.menu;
  MenuView m;
  m.slot = slot;
  m.title = slot == SourceSlot::Camera        ? "Choose a camera"
            : slot == SourceSlot::SystemAudio ? "Capture what plays on"
                                              : "Choose a microphone";
  m.empty_text = slot == SourceSlot::Camera        ? "No cameras found"
                 : slot == SourceSlot::SystemAudio ? "No audio outputs found"
                                                   : "No microphones found";
  m.refresh_label = "Refresh list";
  const auto& current = snap.source(slot);
  for (const auto& d : ui.devices[slot_i(slot)]) {
    const bool is_current = current.status == SourceStatus::Active && current.descriptor &&
                            current.descriptor->device_id == d.device_id;
    m.items.push_back({d.label.empty() ? d.device_id : d.label, is_current});
  }
  v.menu = std::move(m);
}

void build_preflight(const LocalUi& ui, StudioView& v) {
  if (ui.preflight.empty() && !ui.youtube_review) return;
  PreflightView p;
  p.title = "Check before going live";
  p.warnings = ui.preflight;
  p.confirm.label = p.warnings.empty() ? "Go live" : "Go live anyway";
  if (ui.youtube_review) {
    const auto& draft = *ui.youtube_review;
    p.title = "YouTube broadcast";
    p.youtube = YouTubeReviewView{
        field_view("Title", draft.title, "What are you streaming?"),
        field_view("Description (optional)", draft.description, "Tell viewers about this stream"),
        draft.visibility, draft.details().error()};
    if (!youtube_signed_in(ui)) p.youtube->error = "Sign in to YouTube again before going live.";
    p.confirm.enabled = p.youtube->error.empty();
  }
  p.cancel = {"Cancel", true, false, false, Tone::Neutral};
  v.preflight = std::move(p);
}

void build_dialog(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.close_dialog && !ui.closing) return;
  DialogView d;
  const bool rec = snap.recording.phase == RecordingPhase::Recording ||
                   snap.recording.phase == RecordingPhase::Starting;
  const bool live = std::any_of(snap.destinations.begin(), snap.destinations.end(),
                                [](const DestinationState& x) { return x.busy(); });
  d.title = "Outputs are still running";
  if (ui.closing) {
    d.waiting = true;
    d.body = "Stopping. OBSUnix closes once the recording is finalized and the broadcast has ended.";
  } else if (rec && live) {
    d.body = "A recording and a broadcast are active. Closing now would end both.";
  } else if (live) {
    d.body = "A broadcast is active. Closing now would end it.";
  } else {
    d.body = "A recording is in progress. Closing now would finish and save it first.";
  }
  d.keep_open = {"Keep studio open", true, false, false, Tone::Neutral};
  d.stop_and_close = {"Stop and close", !ui.closing, ui.closing, false, Tone::Bad};
  v.dialog = std::move(d);
}

}  // namespace

std::string format_elapsed(MediaTime elapsed) {
  auto secs = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
  if (secs < 0) secs = 0;
  char buf[32];
  if (secs >= 3600) {
    std::snprintf(buf, sizeof buf, "%lld:%02lld:%02lld", static_cast<long long>(secs / 3600),
                  static_cast<long long>((secs / 60) % 60), static_cast<long long>(secs % 60));
  } else {
    std::snprintf(buf, sizeof buf, "%02lld:%02lld", static_cast<long long>(secs / 60),
                  static_cast<long long>(secs % 60));
  }
  return buf;
}

std::string layout_label(Layout layout) {
  switch (layout) {
    case Layout::ScreenOnly: return "Screen only";
    case Layout::CameraOnly: return "Camera only";
    case Layout::ScreenWithCameraOverlay: return "Screen + camera";
  }
  return {};
}

std::string canvas_label(CanvasId canvas) {
  return canvas == CanvasId::Horizontal ? "Horizontal" : "Vertical";
}

std::string source_label(SourceSlot slot) {
  switch (slot) {
    case SourceSlot::Screen: return "Screen";
    case SourceSlot::Camera: return "Camera";
    case SourceSlot::Microphone: return "Microphone";
    case SourceSlot::SystemAudio: return "System audio";
  }
  return {};
}

std::string public_endpoint(std::string_view endpoint) {
  if (endpoint.empty()) return "no server";
  const auto scheme = endpoint.find("://");
  if (scheme == std::string_view::npos) return "not an rtmp:// URL";
  const auto host_start = scheme + 3;
  const auto host_end = std::min(endpoint.find_first_of("/?#", host_start), endpoint.size());
  auto host = endpoint.substr(host_start, host_end - host_start);
  if (const auto at = host.rfind('@'); at != std::string_view::npos) host.remove_prefix(at + 1);
  return host.empty() ? "no server" : string(host);
}

SourceSlot selected_layer(const Snapshot& snap, const LocalUi& ui) {
  if (ui.layer) return *ui.layer;
  if (const Scene* scene = snap.scene.active_scene()) {
    const auto& layers = scene->canvas(ui.canvas).layers;
    if (layers[1].visible) return layers[1].slot;
    if (layers[0].visible) return layers[0].slot;
    return layers[1].slot;
  }
  return SourceSlot::Screen;
}

std::optional<OverlayId> selected_overlay(const Snapshot& snap, const LocalUi& ui) {
  const Scene* scene = snap.scene.active_scene();
  if (ui.overlay && scene && scene->overlay(*ui.overlay)) return ui.overlay;
  return std::nullopt;
}

std::string overlay_name(const Overlay& overlay) {
  if (overlay.kind == OverlayKind::Text) return overlay.content;
  const auto slash = overlay.content.find_last_of('/');
  return slash == string::npos ? overlay.content : overlay.content.substr(slash + 1);
}

std::vector<std::string> preflight_warnings(const Snapshot& snap, bool mic_silent) {
  const bool startable = std::any_of(
      snap.destinations.begin(), snap.destinations.end(), [&](const DestinationState& d) {
        return d.enabled && d.destination.key_set && scene_visibility(snap, d.canvas).any();
      });
  if (!startable) return {};

  std::vector<string> out;
  const auto mic = snap.source(SourceSlot::Microphone).status;
  if (mic != SourceStatus::Active) {
    out.push_back(snap.source(SourceSlot::SystemAudio).status == SourceStatus::Active &&
                          !snap.scene.system_audio.muted && snap.scene.system_audio.gain > 0.0f
                      ? "No microphone is on: viewers will hear only your computer's audio."
                      : "No microphone is on: viewers will hear nothing.");
  } else if (snap.scene.mic.muted) {
    out.push_back("The microphone is muted.");
  } else if (snap.scene.mic.gain <= 0.0f) {
    out.push_back("The microphone volume is at 0%.");
  } else if (mic_silent) {
    out.push_back("The microphone has picked up no sound for a few seconds.");
  }

  const Scene* scene = snap.scene.active_scene();
  if (!scene) return out;
  for (const SourceSlot slot : {SourceSlot::Screen, SourceSlot::Camera}) {
    if (snap.source(slot).status == SourceStatus::Active) continue;
    // Only the canvases that are about to be sent.
    string where;
    for (const CanvasId canvas : kAllCanvases) {
      const bool sent = std::any_of(
          snap.destinations.begin(), snap.destinations.end(),
          [&](const DestinationState& d) { return d.enabled && d.canvas == canvas; });
      if (!sent || !scene->canvas(canvas).layer(slot).visible) continue;
      if (!where.empty()) where += " and ";
      where += canvas == CanvasId::Horizontal ? "horizontal" : "vertical";
    }
    if (!where.empty()) {
      out.push_back(source_label(slot) + " is shown on the " + where +
                    " picture but has no image.");
    }
  }
  return out;
}

std::string default_scene_name(const Snapshot& snap, const ScenePrompt& prompt) {
  const auto taken = [&](const string& name) {
    return std::any_of(snap.scene.scenes.begin(), snap.scene.scenes.end(),
                       [&](const Scene& s) { return s.name == name; });
  };
  const Scene* subject = snap.scene.find(prompt.scene);
  if (prompt.kind == ScenePrompt::Kind::Rename) return subject ? subject->name : "Scene";
  if (prompt.kind == ScenePrompt::Kind::Duplicate && subject) {
    string name = subject->name + " copy";
    for (int n = 2; taken(name); ++n) name = subject->name + " copy " + std::to_string(n);
    return name;
  }
  for (std::size_t n = snap.scene.scenes.size() + 1;; ++n) {
    const string name = "Scene " + std::to_string(n);
    if (!taken(name)) return name;
  }
}

const DestinationState* youtube_destination(const Snapshot& snapshot) {
  for (const auto& d : snapshot.destinations) {
    if (d.name == kYouTubeDestination) return &d;
  }
  return nullptr;
}

std::string default_destination_name(const Snapshot& snap) {
  const auto taken = [&](const string& name) {
    return std::any_of(snap.destinations.begin(), snap.destinations.end(),
                       [&](const DestinationState& d) { return d.name == name; });
  };
  for (std::size_t n = snap.destinations.size() + 1;; ++n) {
    const string name = "Destination " + std::to_string(n);
    if (!taken(name)) return name;
  }
}

StudioView build_view(const Snapshot& snap, const LocalUi& ui) {
  StudioView v;
  v.workspace = ui.workspace;
  build_scenes(snap, ui, v);
  build_canvases(snap, ui, v);
  build_layer_panel(ui, v);
  build_overlays(snap, ui, v);
  build_layouts(snap, ui, v);
  v.screen = build_source_row(snap.source(SourceSlot::Screen), ui);
  v.camera = build_source_row(snap.source(SourceSlot::Camera), ui);
  v.mic = build_audio_strip(snap, ui, SourceSlot::Microphone);
  v.system_audio = build_audio_strip(snap, ui, SourceSlot::SystemAudio);
  build_location(snap, ui, v);
  build_video(snap, ui, v);
  build_recording(snap, ui, v);
  build_broadcast(snap, ui, v);
  build_chat(ui, v);
  build_session(snap, ui, v);
  v.notice = ui.notice;
  // One modal layer at a time; the close dialog wins.
  build_dialog(snap, ui, v);
  if (v.dialog) v.video_dialog.reset();
  if (!v.dialog) build_preflight(ui, v);
  if (!v.dialog) build_editor(snap, ui, v);
  if (!v.dialog && !v.editor) build_prompt(snap, ui, v);
  if (!v.dialog && !v.editor && !v.prompt) build_overlay_editor(ui, v);
  if (!v.dialog && !v.preflight && !v.editor && !v.prompt && !v.overlay_editor) {
    build_accounts_dialog(snap, ui, v);
  }
  if (!v.dialog && !v.preflight && !v.editor && !v.prompt && !v.overlay_editor && !v.video_dialog &&
      !v.accounts_dialog) {
    build_menu(snap, ui, v);
  }
  return v;
}

std::vector<ControlId> focus_order(const StudioView& v) {
  std::vector<ControlId> order;
  const auto add = [&](ControlId id, bool enabled = true) {
    if (enabled) order.push_back(id);
  };
  if (v.dialog) {
    add(control(Action::KeepOpen));
    add(control(Action::StopOutputsAndClose), v.dialog->stop_and_close.enabled);
    return order;
  }
  if (v.preflight) {
    if (v.preflight->youtube) {
      add(control(Action::FieldStreamTitle));
      add(control(Action::FieldStreamDescription));
      for (const auto who : kVisibilities) {
        add(control(Action::ChooseVisibility, static_cast<std::int64_t>(who)));
      }
    }
    add(control(Action::CancelGoLive));
    add(control(Action::ConfirmGoLive), v.preflight->confirm.enabled);
    return order;
  }
  if (v.video_dialog) {
    const bool open = !v.video_dialog->locked;
    for (const auto r : kResolutions) {
      add(control(Action::VideoResolution, static_cast<std::int64_t>(r)), open);
    }
    for (const auto fps : kFrameRates) add(control(Action::VideoFrameRate, fps), open);
    for (const auto kbps : kBitratesKbps) add(control(Action::VideoBitrate, kbps), open);
    add(control(Action::CloseVideo));
    return order;
  }
  if (v.editor) {
    for (std::size_t i = 0; i < kStreamServices.size(); ++i) {
      add(control(Action::DestinationService, static_cast<std::int64_t>(i)));
    }
    add(control(Action::FieldDestinationName));
    add(control(Action::FieldEndpoint));
    add(control(Action::FieldKey));
    for (const CanvasId c : kAllCanvases) add(control(Action::DestinationCanvas, c));
    add(control(Action::DeleteDestination), v.editor->remove && v.editor->remove->enabled);
    add(control(Action::CancelDestination));
    add(control(Action::SaveDestination));
    return order;
  }
  if (v.prompt) {
    add(control(Action::FieldSceneName), v.prompt->field.has_value());
    add(control(Action::CancelPrompt));
    add(control(Action::ConfirmPrompt));
    return order;
  }
  if (v.accounts_dialog) {
    const auto& d = *v.accounts_dialog;
    for (const auto p : kPlatforms) add(control(Action::AccountsPlatform, p));
    add(control(Action::FieldClientId), d.client_id.has_value());
    add(control(Action::FieldClientSecret), d.client_secret.has_value());
    add(control(Action::FieldStreamTitle), d.title.has_value());
    add(control(Action::FieldStreamCategory), d.category.has_value());
    for (const auto who : kVisibilities) {
      add(control(Action::ChooseVisibility, static_cast<std::int64_t>(who)),
          d.visibility.has_value());
    }
    add(control(Action::AddAccountDestination),
        d.add_destination && d.add_destination->enabled);
    add(control(d.secondary_action), d.secondary && d.secondary->enabled);
    add(control(Action::CloseAccounts));
    add(control(d.primary_action), d.primary && d.primary->enabled);
    return order;
  }
  if (v.overlay_editor) {
    const auto& e = *v.overlay_editor;
    add(control(Action::FieldOverlay), e.content.enabled);
    add(control(Action::BrowseImage), e.browse && e.browse->enabled);
    if (e.kind == OverlayKind::Text) {
      for (const auto color : kTextColors) {
        add(control(Action::OverlayColor, static_cast<std::int64_t>(color)));
      }
      add(control(Action::OverlayBackdrop, 1));
      add(control(Action::OverlayBackdrop, 0));
    }
    add(control(Action::DeleteOverlay), e.remove && e.remove->enabled);
    add(control(Action::CancelOverlay));
    add(control(Action::SaveOverlay), e.save.enabled);
    return order;
  }
  if (v.menu) {
    for (std::size_t i = 0; i <= v.menu->items.size(); ++i) {
      add(control(Action::PickMenuItem, static_cast<std::int64_t>(i)));
    }
    return order;
  }

  if (v.workspace.fullscreen) return {control(Action::Fullscreen)};
  if (v.workspace.panels_open) {
    for (std::size_t i = 0; i < PanelCount; ++i) {
      add(control(Action::TogglePanel, static_cast<std::int64_t>(i)));
    }
    add(control(Action::ResetPanels));
    add(control(Action::Panels));
    return order;
  }

  // Follow the toolbar, previews, then each dock panel from left to right.
  for (const auto& l : v.layouts) add(control(Action::SetLayout, l.layout));
  for (const CanvasId c : kAllCanvases) add(control(Action::EditCanvas, c));
  add(control(Action::UndoScene), v.scenes.undo.enabled);
  add(control(Action::RedoScene), v.scenes.redo.enabled);
  add(control(Action::Fullscreen));
  add(control(Action::Panels));
  add(control(Action::OpenVideo));
  for (const CanvasId c : kAllCanvases) add(control(Action::Canvas, c));
  add(control(Action::DismissNotice), v.notice.has_value());

  const auto add_source = [&](const SourceRow& r) {
    add(control(Action::ChooseSource, r.slot));
    add(control(Action::RemoveSource, r.slot), r.remove.enabled);
  };
  const Dock& dock = v.workspace.dock;
  if (dock.next(0) < PanelCount) add(control(Action::ResizeDock));
  if (dock.visible[Scenes]) {
    add(control(Action::NewScene), v.scenes.create.enabled);
    add(control(Action::DuplicateScene), v.scenes.duplicate.enabled);
    add(control(Action::RenameScene), v.scenes.rename.enabled);
    add(control(Action::RemoveScene), v.scenes.remove.enabled);
    for (const auto& row : v.scenes.rows) add(control(Action::SelectScene, row.id));
    add(control(Action::ResizePanel, Scenes), dock.next(Scenes + 1) < PanelCount);
  }
  if (dock.visible[Sources]) {
    add(control(Action::FillLayer), v.layers.fill.enabled);
    for (const auto& row : v.layers.rows) {
      add(control(Action::SelectLayer, row.slot));
      add(control(Action::SwapLayers, row.slot));
      add(control(Action::ToggleLayer, row.slot));
      add_source(row.slot == SourceSlot::Screen ? v.screen : v.camera);
    }
    add(control(Action::AddTextOverlay), v.overlays.add_text.enabled);
    add(control(Action::AddImageOverlay), v.overlays.add_image.enabled);
    for (const auto& row : v.overlays.rows) {
      add(control(Action::ToggleOverlay, row.id));
      add(control(Action::SelectOverlay, row.id));
      add(control(Action::EditOverlay, row.id));
    }
    add(control(Action::ResizePanel, Sources), dock.next(Sources + 1) < PanelCount);
  }
  if (dock.visible[Mixer]) {
    add_source(v.mic.device);
    add(control(Action::ToggleMicDenoise));
    add(control(Action::ToggleMute));
    add(control(Action::MicGain));
    const auto& system = v.system_audio.device;
    add_source(system);
    add(control(Action::ToggleSystemMute), system.active);
    add(control(Action::SystemGain), system.active);
    add(control(Action::ResizePanel, Mixer), dock.next(Mixer + 1) < PanelCount);
  }
  if (dock.visible[Destinations]) {
    if (v.chat) {
      add(control(Action::BroadcastTab, std::int64_t{0}));
      add(control(Action::BroadcastTab, std::int64_t{1}));
    }
    if (v.chat && v.chat->open) {
      for (const auto& row : v.chat->accounts) {
        add(control(Action::ToggleChat, row.platform), row.toggle.enabled);
      }
      add(control(Action::OpenAccounts));
    } else {
      add(control(Action::AddDestination));
      for (const auto& row : v.broadcast.rows) {
        add(control(Action::EditDestination, row.id), row.edit.enabled);
        add(control(Action::ToggleDestination, row.id));
        add(control(Action::RetryDestination, row.id), row.retry && row.retry->enabled);
      }
    }
    add(control(Action::ResizePanel, Destinations), dock.next(Destinations + 1) < PanelCount);
  }
  if (dock.visible[Controls]) {
    add(control(Action::ToggleBroadcast), v.broadcast.action.enabled);
    add(control(Action::ToggleRecording), v.recording.action.enabled);
    add(control(Action::EditLocation), v.location.enabled);
    add(control(Action::ChooseRecordingFolder),
        v.recording.choose_folder && v.recording.choose_folder->enabled);
    add(control(Action::RecoverRecording), v.recording.recover && v.recording.recover->enabled);
    add(control(Action::OpenFolder), v.recording.show_open_folder);
  }
  return order;
}

}  // namespace obsunix::ui
