#include "obsunix/media/core_binder.hpp"

namespace obsunix::media {

void CoreMediaBinder::apply_scene(const SceneState& scene) {
  // A client-side state without scenes only knows the preset.
  if (const Scene* active = scene.active_scene()) {
    engine_.set_scene(*active);
  } else {
    engine_.set_layout(scene.layout);
  }
  engine_.set_mic_settings(scene.mic);
}

void CoreMediaBinder::apply_source(const SourceState& source) {
  const auto index = slot_index(source.slot);
  if (source.status == SourceStatus::Active && source.session) {
    if (active_[index] != source.session) {
      engine_.activate_source(source.slot, source.session);
      active_[index] = source.session;
    }
    return;
  }
  // Disabled, Unavailable, Failed, or an open that has not produced a source.
  if (active_[index]) {
    engine_.clear_source(source.slot, active_[index]);
    active_[index] = {};
  }
}

void CoreMediaBinder::on_snapshot(const Snapshot& snapshot) {
  apply_scene(snapshot.scene);
  for (const auto& source : snapshot.sources) apply_source(source);
}

void CoreMediaBinder::on_update(const Update& update) {
  if (const auto* scene = std::get_if<SceneChanged>(&update.event)) {
    apply_scene(scene->state);
  } else if (const auto* source = std::get_if<SourceChanged>(&update.event)) {
    apply_source(source->state);
  }
}

}  // namespace obsunix::media
