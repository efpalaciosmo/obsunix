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
  engine_.set_system_audio_settings(scene.system_audio);
}

void CoreMediaBinder::apply_video(const VideoSettings& video) {
  const auto size = canvas_size(CanvasId::Horizontal, video.resolution);
  // The core only offers sizes and rates the engine takes.
  (void)engine_.set_video(size.width, size.height, video.fps, video_bitrate_kbps(video));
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
  // Untouched settings leave the engine as it was configured.
  if (snapshot.video != VideoSettings{}) apply_video(snapshot.video);
  apply_scene(snapshot.scene);
  for (const auto& source : snapshot.sources) apply_source(source);
}

void CoreMediaBinder::on_update(const Update& update) {
  if (const auto* scene = std::get_if<SceneChanged>(&update.event)) {
    apply_scene(scene->state);
  } else if (const auto* source = std::get_if<SourceChanged>(&update.event)) {
    apply_source(source->state);
  } else if (const auto* video = std::get_if<VideoChanged>(&update.event)) {
    apply_video(video->settings);
  }
}

}  // namespace obsunix::media
