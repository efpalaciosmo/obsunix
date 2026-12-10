#include "obsunix/state.hpp"

#include <type_traits>

namespace obsunix {

bool Snapshot::outputs_idle() const noexcept {
  const bool recording_idle = recording.phase == RecordingPhase::Idle ||
                              recording.phase == RecordingPhase::Saved ||
                              recording.phase == RecordingPhase::Failed;
  const bool stream_idle = stream.phase == StreamPhase::Idle ||
                           stream.phase == StreamPhase::Failed;
  bool destinations_idle = true;
  for (const auto& d : destinations) destinations_idle = destinations_idle && !d.busy();
  return recording_idle && stream_idle && destinations_idle;
}

SceneVisibility scene_visibility(const Snapshot& snapshot, CanvasId canvas) noexcept {
  const bool screen = snapshot.source(SourceSlot::Screen).status == SourceStatus::Active;
  const bool camera = snapshot.source(SourceSlot::Camera).status == SourceStatus::Active;
  if (const Scene* scene = snapshot.scene.active_scene()) {
    const auto& layers = scene->canvas(canvas);
    return {screen && layers.layer(SourceSlot::Screen).visible,
            camera && layers.layer(SourceSlot::Camera).visible};
  }
  // A client-side snapshot without scenes: only the preset is known.
  switch (snapshot.scene.layout) {
    case Layout::ScreenOnly: return {screen, false};
    case Layout::CameraOnly: return {false, camera};
    case Layout::ScreenWithCameraOverlay: return {screen, camera};
  }
  return {};
}

void apply_update(Snapshot& snapshot, const Update& update) {
  snapshot.sequence = update.sequence;
  std::visit(
      [&](const auto& event) {
        using T = std::decay_t<decltype(event)>;
        if constexpr (std::is_same_v<T, SourceChanged>) {
          snapshot.source(event.state.slot) = event.state;
        } else if constexpr (std::is_same_v<T, SceneChanged>) {
          snapshot.scene = event.state;
        } else if constexpr (std::is_same_v<T, RecordingChanged>) {
          snapshot.recording = event.state;
        } else if constexpr (std::is_same_v<T, StreamChanged>) {
          snapshot.stream = event.state;
        } else if constexpr (std::is_same_v<T, DestinationsChanged>) {
          snapshot.destinations = event.destinations;
          snapshot.broadcasting = event.broadcasting;
        }
        // SourcesListed and CommandRejected do not change the snapshot.
      },
      update.event);
}

std::string redact(std::string text, std::string_view secret) {
  if (secret.empty()) return text;
  std::size_t pos = 0;
  while ((pos = text.find(secret, pos)) != std::string::npos) {
    text.replace(pos, secret.size(), "***");
    pos += 3;
  }
  return text;
}

}  // namespace obsunix
