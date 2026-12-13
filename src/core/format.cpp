#include "obsunix/format.hpp"

#include <sstream>
#include <type_traits>

namespace obsunix {
namespace {

std::string_view name(SourceStatus s) {
  switch (s) {
    case SourceStatus::Disabled: return "disabled";
    case SourceStatus::Opening: return "opening";
    case SourceStatus::Active: return "active";
    case SourceStatus::Unavailable: return "unavailable";
    case SourceStatus::Failed: return "failed";
  }
  return "?";
}

std::string_view name(RecordingPhase p) {
  switch (p) {
    case RecordingPhase::Idle: return "idle";
    case RecordingPhase::Starting: return "starting";
    case RecordingPhase::Recording: return "recording";
    case RecordingPhase::Finalizing: return "finalizing";
    case RecordingPhase::Saved: return "saved";
    case RecordingPhase::Failed: return "failed";
  }
  return "?";
}

std::string_view name(StreamPhase p) {
  switch (p) {
    case StreamPhase::Idle: return "idle";
    case StreamPhase::Connecting: return "connecting";
    case StreamPhase::Live: return "live";
    case StreamPhase::Stopping: return "stopping";
    case StreamPhase::Failed: return "failed";
    case StreamPhase::Reconnecting: return "reconnecting";
  }
  return "?";
}

void put(std::ostream& os, const std::optional<Reason>& r) {
  if (r) os << " reason=" << to_string(r->kind) << ":\"" << r->message << '"';
}

void put(std::ostream& os, const SourceState& s) {
  os << "source " << to_string(s.slot) << " status=" << name(s.status)
     << " session=" << s.session.value << " pending=" << s.pending_session.value;
  if (s.descriptor) os << " device=\"" << s.descriptor->device_id << '"';
  put(os, s.reason);
}

void put(std::ostream& os, const SceneState& s) {
  os << "scene layout=" << to_string(s.layout) << " mic.gain=" << s.mic.gain
     << " mic.muted=" << (s.mic.muted ? "yes" : "no") << (s.mic.noise_suppression ? " mic.denoise=yes" : "")
     << " system.gain=" << s.system_audio.gain
     << " system.muted=" << (s.system_audio.muted ? "yes" : "no") << " active=" << s.active.value
     << " scenes=" << s.scenes.size();
  for (const auto& scene : s.scenes) {
    os << " [" << scene.id.value << " \"" << scene.name << '"';
    for (auto canvas : kAllCanvases) {
      os << ' ' << to_string(canvas) << ':';
      for (const auto& l : scene.canvas(canvas).layers) {
        os << ' ' << to_string(l.slot) << (l.visible ? "+" : "-") << l.rect.x << ',' << l.rect.y
           << ',' << l.rect.width << 'x' << l.rect.height;
      }
    }
    for (const auto& o : scene.overlays) {
      os << " overlay " << o.id.value << (o.kind == OverlayKind::Text ? " text \"" : " image \"")
         << o.content << '"';
      for (auto canvas : kAllCanvases) {
        const auto& box = o.box(canvas);
        os << ' ' << (box.visible ? "+" : "-") << box.rect.x << ',' << box.rect.y << ','
           << box.rect.width << 'x' << box.rect.height;
      }
    }
    os << ']';
  }
}

void put(std::ostream& os, const RecordingState& s) {
  os << "recording phase=" << name(s.phase) << " session=" << s.session.value
     << " location=\"" << s.location.string() << '"';
  if (s.saved_path) os << " saved=\"" << s.saved_path->string() << '"';
  if (s.partial_path) os << " partial=\"" << s.partial_path->string() << '"';
  put(os, s.reason);
}

void put(std::ostream& os, const std::vector<DestinationState>& list, bool broadcasting) {
  os << "destinations broadcasting=" << (broadcasting ? "yes" : "no") << " count=" << list.size();
  for (const auto& d : list) {
    os << " [" << d.id.value << " \"" << d.name << "\" " << to_string(d.canvas)
       << " enabled=" << (d.enabled ? "yes" : "no") << " phase=" << name(d.phase)
       << " session=" << d.session.value << " endpoint=\"" << d.destination.endpoint << "\" key="
       << (d.destination.key_set ? d.destination.masked_key : "unset");
    put(os, d.reason);
    os << ']';
  }
}

void put(std::ostream& os, const VideoSettings& v) {
  os << "video " << to_string(v.resolution) << " fps=" << v.fps << " bitrate=";
  if (v.bitrate_kbps == 0) {
    os << "auto";
  } else {
    os << v.bitrate_kbps;
  }
}

}  // namespace

std::string to_text(const Update& update) {
  std::ostringstream os;
  os << '#' << update.sequence;
  if (update.cause) os << " cmd=" << update.cause->value;
  os << ' ';
  std::visit(
      [&](const auto& e) {
        using T = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<T, SourcesListed>) {
          os << "listed " << to_string(e.slot) << " count=" << e.sources.size();
        } else if constexpr (std::is_same_v<T, CommandRejected>) {
          os << "rejected";
          put(os, e.reason);
        } else if constexpr (std::is_same_v<T, DestinationsChanged>) {
          put(os, e.destinations, e.broadcasting);
        } else if constexpr (std::is_same_v<T, VideoChanged>) {
          put(os, e.settings);
        } else {
          put(os, e.state);
        }
      },
      update.event);
  return os.str();
}

std::string to_text(const Snapshot& snapshot) {
  std::ostringstream os;
  os << "snapshot #" << snapshot.sequence << '\n';
  put(os, snapshot.scene);
  os << '\n';
  for (auto slot : kAllSlots) {
    put(os, snapshot.source(slot));
    os << '\n';
  }
  put(os, snapshot.recording);
  os << '\n';
  put(os, snapshot.destinations, snapshot.broadcasting);
  os << '\n';
  put(os, snapshot.video);
  os << '\n';
  return os.str();
}

}  // namespace obsunix
