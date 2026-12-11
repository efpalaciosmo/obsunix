#pragma once

#include <array>

#include "obsunix/core.hpp"
#include "obsunix/media/engine.hpp"

namespace obsunix::media {

// Keeps a MediaEngine in step with the core's state: the active scene's layers
// on both canvases, the video settings, audio gain and mute, and which capture session is current for
// each slot. Subscribe it to the core (Core::subscribe) and pump the core as
// usual; it runs on the core thread and only calls the engine's thread-safe
// setters.
//
// Source rules (docs/contracts.md "Commands and events"): the engine accepts
// frames of the slot's Active session; during a replacement the old session
// stays current until the core reports the new one Active; when the slot stops
// being Active (removed, lost, failed) the engine drops the picture and its
// frames, and an ended session is not adopted again.
class CoreMediaBinder final : public StateObserver {
 public:
  explicit CoreMediaBinder(MediaEngine& engine) : engine_(engine) {}

  void on_snapshot(const Snapshot& snapshot) override;
  void on_update(const Update& update) override;

 private:
  void apply_scene(const SceneState& scene);
  void apply_source(const SourceState& source);
  void apply_video(const VideoSettings& video);

  MediaEngine& engine_;
  std::array<SessionId, kSlotCount> active_{};
};

}  // namespace obsunix::media
