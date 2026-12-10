#include "model.hpp"

#include <algorithm>
#include <chrono>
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
bool stream_busy(StreamPhase p) {
  return p == StreamPhase::Connecting || p == StreamPhase::Live || p == StreamPhase::Stopping;
}

string slot_title(SourceSlot s) {
  switch (s) {
    case SourceSlot::Screen: return "Screen";
    case SourceSlot::Camera: return "Camera";
    case SourceSlot::Microphone: return "Microphone";
  }
  return {};
}

SourceRow build_source_row(const SourceState& s, const LocalUi& ui) {
  SourceRow row;
  row.slot = s.slot;
  row.title = slot_title(s.slot);
  const bool screen = s.slot == SourceSlot::Screen;
  const auto idx = slot_i(s.slot);
  const string label = s.descriptor ? s.descriptor->label : string{};

  switch (s.status) {
    case SourceStatus::Disabled:
      row.name = screen ? "No display or window selected"
                        : (s.slot == SourceSlot::Camera ? "No camera selected"
                                                        : "No microphone selected");
      row.status = {"Not selected", Tone::Neutral};
      break;
    case SourceStatus::Opening:
      row.name = screen ? "Waiting for your selection" : "Opening the device";
      row.status = {screen ? "Choosing\xE2\x80\xA6" : "Opening\xE2\x80\xA6", Tone::Warn};
      row.detail = screen ? "Pick a display or window in the desktop dialog." : "";
      break;
    case SourceStatus::Active: {
      row.active = true;
      row.name = label.empty() ? "Selected source" : label;
      if (screen) {
        const bool window = s.descriptor && s.descriptor->share_kind == ShareKind::Window;
        const bool display = s.descriptor && s.descriptor->share_kind == ShareKind::Display;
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
      row.status = {screen ? "Sharing ended"
                           : (s.slot == SourceSlot::Camera ? "Camera disconnected"
                                                           : "Microphone disconnected"),
                    Tone::Bad};
      row.detail = s.reason && !s.reason->message.empty() ? s.reason->message : "Select it again.";
      row.detail_tone = Tone::Bad;
      break;
    case SourceStatus::Failed: {
      row.name = screen ? "No display or window selected" : "Could not open the device";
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

string preview_caption(const Snapshot& snap) {
  const auto vis = scene_visibility(snap);
  switch (snap.scene.layout) {
    case Layout::ScreenOnly:
      return vis.screen ? "Viewers see the screen" : "Viewers see nothing yet";
    case Layout::CameraOnly:
      return vis.camera ? "Viewers see the camera" : "Viewers see nothing yet";
    case Layout::ScreenWithCameraOverlay:
      if (vis.screen && vis.camera) return "Viewers see the screen with the camera overlaid";
      if (vis.screen) return "Viewers see the screen (camera unavailable)";
      if (vis.camera) return "Viewers see the camera (screen unavailable)";
      return "Viewers see nothing yet";
  }
  return {};
}

void build_preview(const Snapshot& snap, PreviewView& out) {
  const auto vis = scene_visibility(snap);
  out.has_video = vis.any();
  out.caption = preview_caption(snap);
  if (out.has_video) return;
  const auto& screen = snap.source(SourceSlot::Screen);
  const auto& camera = snap.source(SourceSlot::Camera);
  const auto wants_screen = snap.scene.layout != Layout::CameraOnly;
  const auto wants_camera = snap.scene.layout != Layout::ScreenOnly;
  if (wants_screen && screen.status == SourceStatus::Unavailable) {
    out.empty_title = "Screen sharing ended";
    out.empty_detail = "Choose a display or window under Sources to continue.";
  } else if (wants_camera && !wants_screen && camera.status == SourceStatus::Unavailable) {
    out.empty_title = "Camera disconnected";
    out.empty_detail = "Choose a camera under Sources to continue.";
  } else if (wants_screen && screen.status == SourceStatus::Opening) {
    out.empty_title = "Waiting for your selection";
    out.empty_detail = "Pick a display or window in the desktop dialog.";
  } else if (!wants_screen) {
    out.empty_title = "No camera in the scene";
    out.empty_detail = "Choose a camera under Sources, or switch the layout.";
  } else {
    out.empty_title = "Nothing to show yet";
    out.empty_detail = "Share a display or window under Sources to see the preview.";
  }
}

void build_layouts(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  constexpr std::array<Layout, 3> order{Layout::ScreenOnly, Layout::CameraOnly,
                                        Layout::ScreenWithCameraOverlay};
  for (std::size_t i = 0; i < order.size(); ++i) {
    v.layouts[i].layout = order[i];
    v.layouts[i].label = layout_label(order[i]);
    v.layouts[i].selected = snap.scene.layout == order[i];
    v.layouts[i].pending = ui.pending.layout == order[i] && !v.layouts[i].selected;
  }
}

void build_mic(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const auto& s = snap.source(SourceSlot::Microphone);
  v.mic.device = build_source_row(s, ui);
  v.mic.gain = ui.gain_drag.value_or(snap.scene.mic.gain);
  v.mic.gain_pending = ui.gain_drag.has_value() || ui.pending.gain;
  v.mic.gain_text = percent(v.mic.gain);
  v.mic.muted = snap.scene.mic.muted;
  v.mic.mute.label = v.mic.muted ? "Unmute" : "Mute";
  v.mic.mute.active = v.mic.muted;
  v.mic.mute.tone = v.mic.muted ? Tone::Bad : Tone::Neutral;
  v.mic.mute.pending = ui.pending.mute;
  v.mic.level = ui.mic_level;
  v.mic.meter_live = s.status == SourceStatus::Active && !v.mic.muted;
}

void build_location(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  v.location.label = "Save to";
  v.location.text = ui.location.text;
  v.location.cursor = std::min(ui.location.cursor, v.location.text.size());
  v.location.placeholder = "/path/to/folder";
  v.location.enabled = !recording_busy(snap.recording.phase) && !ui.choosing_recording_folder;
}

void build_destination(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  v.endpoint.label = "Destination";
  v.endpoint.text = ui.endpoint.text;
  v.endpoint.cursor = std::min(ui.endpoint.cursor, v.endpoint.text.size());
  v.endpoint.placeholder = "rtmps://live.example.com/app";
  v.endpoint.enabled = !stream_busy(snap.stream.phase);

  v.key.label = "Stream key";
  v.key.placeholder = "Paste or type the key";
  v.key.enabled = v.endpoint.enabled;
  // Never the key itself: bullets for what was typed, or the core's fixed mask
  // if the key was set elsewhere.
  const string bullet = "\xE2\x80\xA2";
  if (ui.key.text.empty()) {
    v.key.text = snap.stream.destination.key_set ? snap.stream.destination.masked_key : string{};
    v.key.cursor = v.key.text.size();
  } else {
    for (std::size_t n = utf8_length(ui.key.text); n > 0; --n) v.key.text += bullet;
    // Map the code point cursor onto the bullet string.
    const auto before = utf8_length(std::string_view(ui.key.text).substr(
        0, std::min(ui.key.cursor, ui.key.text.size())));
    v.key.cursor = before * bullet.size();
  }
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
      o.hint = "Needs an available video source";
    } else if (ui.location.text.empty() && r.location.empty()) {
      o.hint = ui.can_choose_recording_folder ? "Choose a folder to save into" : "Enter a folder to save into";
    }
  }
  if (ui.can_choose_recording_folder) {
    o.choose_folder = Button{"Browse…", !recording_busy(r.phase) && !ui.choosing_recording_folder,
                             ui.choosing_recording_folder, false, Tone::Neutral};
    if (ui.choosing_recording_folder) o.action.enabled = false;
  }
  o.show_open_folder = ui.can_open_folder && r.phase == RecordingPhase::Saved && r.saved_path;
  o.open_folder = {"Open folder", true, false, false, Tone::Neutral};
}

void build_stream(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const auto& s = snap.stream;
  auto& o = v.stream;
  o.title = "Live stream";
  o.action.label = "Go live";
  switch (s.phase) {
    case StreamPhase::Idle:
      o.status = {"Not live", Tone::Neutral};
      break;
    case StreamPhase::Connecting:
      o.status = {"Connecting\xE2\x80\xA6", Tone::Warn};
      o.action = {"Stop", true, true, false, Tone::Bad};
      o.detail = "Waiting for the destination to accept the stream.";
      break;
    case StreamPhase::Live:
      o.status = {"Live", Tone::Bad};
      o.elapsed = format_elapsed(ui.now - s.since);
      o.action = {"Stop streaming", true, false, true, Tone::Bad};
      break;
    case StreamPhase::Reconnecting:
      o.status = {"Reconnecting\xE2\x80\xA6", Tone::Warn};
      o.action = {"Stop", true, false, false, Tone::Bad};
      break;
    case StreamPhase::Stopping:
      o.status = {"Stopping\xE2\x80\xA6", Tone::Warn};
      o.action = {"Stopping\xE2\x80\xA6", false, true, false, Tone::Neutral};
      break;
    case StreamPhase::Failed:
      o.status = {"Failed", Tone::Bad};
      o.action.label = "Try again";
      o.detail = s.reason && !s.reason->message.empty() ? s.reason->message : "The stream failed.";
      o.detail_tone = Tone::Bad;
      break;
  }
  if (ui.pending.stream_start && s.phase != StreamPhase::Connecting) {
    o.action.pending = true;
    o.action.enabled = false;
  }
  if (ui.pending.stream_stop) {
    o.action.pending = true;
    o.action.enabled = false;
  }
  if (!stream_busy(s.phase)) {
    if (!scene_visibility(snap).any()) {
      o.hint = "Needs an available video source";
    } else if (ui.endpoint.text.empty() && s.destination.endpoint.empty()) {
      o.hint = "Enter an rtmp:// or rtmps:// destination";
    }
  }
}

void build_session(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  const bool rec = snap.recording.phase == RecordingPhase::Recording;
  const bool live = snap.stream.phase == StreamPhase::Live;
  const bool failed = snap.recording.phase == RecordingPhase::Failed ||
                      snap.stream.phase == StreamPhase::Failed;
  const bool transitioning = snap.recording.phase == RecordingPhase::Starting ||
                             snap.recording.phase == RecordingPhase::Finalizing ||
                             snap.stream.phase == StreamPhase::Connecting ||
                             snap.stream.phase == StreamPhase::Stopping;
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
  } else if (transitioning) {
    text = "Working\xE2\x80\xA6";
    tone = Tone::Warn;
  } else if (scene_visibility(snap).any()) {
    text = "Previewing";
    tone = Tone::Good;
  } else {
    text = "Idle";
  }
  if (failed) {
    text += "  \xE2\x80\xA2  Needs attention";
    if (!live && !rec && !transitioning) tone = Tone::Bad;
  }
  v.session = {text, tone};
  if (ui.preview_drops > 0) {
    v.session_detail = "Preview skipped " + std::to_string(ui.preview_drops) + " frames";
  }
}

void build_menu(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.menu) return;
  const auto slot = *ui.menu;
  MenuView m;
  m.slot = slot;
  m.title = slot == SourceSlot::Camera ? "Choose a camera" : "Choose a microphone";
  m.empty_text = slot == SourceSlot::Camera ? "No cameras found" : "No microphones found";
  m.refresh_label = "Refresh list";
  const auto& current = snap.source(slot);
  for (const auto& d : ui.devices[slot_i(slot)]) {
    const bool is_current = current.status == SourceStatus::Active && current.descriptor &&
                            current.descriptor->device_id == d.device_id;
    m.items.push_back({d.label.empty() ? d.device_id : d.label, is_current});
  }
  v.menu = std::move(m);
}

void build_dialog(const Snapshot& snap, const LocalUi& ui, StudioView& v) {
  if (!ui.close_dialog && !ui.closing) return;
  DialogView d;
  const bool rec = snap.recording.phase == RecordingPhase::Recording ||
                   snap.recording.phase == RecordingPhase::Starting;
  const bool live = snap.stream.phase == StreamPhase::Live ||
                    snap.stream.phase == StreamPhase::Connecting;
  d.title = "Outputs are still running";
  if (ui.closing) {
    d.waiting = true;
    d.body = "Stopping. OBSUnix closes once the recording is finalized and the stream has ended.";
  } else if (rec && live) {
    d.body = "A recording and a live stream are active. Closing now would end both.";
  } else if (live) {
    d.body = "A live stream is active. Closing now would end it.";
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
    case Layout::ScreenWithCameraOverlay: return "Screen with camera overlay";
  }
  return {};
}

StudioView build_view(const Snapshot& snap, const LocalUi& ui) {
  StudioView v;
  build_preview(snap, v.preview);
  build_layouts(snap, ui, v);
  v.screen = build_source_row(snap.source(SourceSlot::Screen), ui);
  v.camera = build_source_row(snap.source(SourceSlot::Camera), ui);
  build_mic(snap, ui, v);
  build_location(snap, ui, v);
  build_destination(snap, ui, v);
  build_recording(snap, ui, v);
  build_stream(snap, ui, v);
  build_session(snap, ui, v);
  build_menu(snap, ui, v);
  build_dialog(snap, ui, v);
  v.notice = ui.notice;
  return v;
}

std::vector<ControlId> focus_order(const StudioView& v) {
  std::vector<ControlId> order;
  if (v.dialog) {
    order.push_back(control(Action::KeepOpen));
    if (v.dialog->stop_and_close.enabled) order.push_back(control(Action::StopOutputsAndClose));
    return order;
  }
  if (v.menu) {
    for (std::size_t i = 0; i <= v.menu->items.size(); ++i) {
      order.push_back(control(Action::PickMenuItem, static_cast<int>(i)));
    }
    return order;
  }
  for (const auto& l : v.layouts) order.push_back(control(Action::SetLayout, static_cast<int>(l.layout)));
  const auto add_source = [&](const SourceRow& r) {
    const int slot = static_cast<int>(r.slot);
    order.push_back(control(Action::ChooseSource, slot));
    if (r.remove.enabled) order.push_back(control(Action::RemoveSource, slot));
  };
  add_source(v.screen);
  add_source(v.camera);
  add_source(v.mic.device);
  order.push_back(control(Action::ToggleMute));
  order.push_back(control(Action::MicGain));
  if (v.location.enabled) order.push_back(control(Action::EditLocation));
  if (v.recording.choose_folder && v.recording.choose_folder->enabled) {
    order.push_back(control(Action::ChooseRecordingFolder));
  }
  if (v.recording.action.enabled) order.push_back(control(Action::ToggleRecording));
  if (v.recording.show_open_folder) order.push_back(control(Action::OpenFolder));
  if (v.endpoint.enabled) {
    order.push_back(control(Action::EditEndpoint));
    order.push_back(control(Action::EditKey));
  }
  if (v.stream.action.enabled) order.push_back(control(Action::ToggleStreaming));
  if (v.notice) order.push_back(control(Action::DismissNotice));
  return order;
}

}  // namespace obsunix::ui
