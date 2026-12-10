#pragma once

// Saved scenes on disk. A small line-based file, written atomically whenever the
// scenes or the selected one change. Holds no destinations and no stream keys.

#include <filesystem>
#include <vector>

#include "obsunix/core.hpp"
#include "obsunix/state.hpp"

namespace obsunix::app {

struct SavedScenes {
  std::vector<Scene> scenes;
  SceneId active;
};

// $XDG_CONFIG_HOME/obsunix/scenes.conf (inside the sandbox in the Flatpak), or
// under $HOME/.config. Empty when neither variable is set.
std::filesystem::path default_scene_file();

// A missing or unreadable file yields no scenes. A file with an unknown header
// or a malformed scene is first copied to "<name>.bak", so saving over it later
// loses nothing; the well-formed scenes are returned.
SavedScenes load_scenes(const std::filesystem::path& file);

bool save_scenes(const std::filesystem::path& file, const SceneState& state);

class SceneStore final : public StateObserver {
 public:
  explicit SceneStore(std::filesystem::path file) : file_(std::move(file)) {}

  void on_snapshot(const Snapshot& snapshot) override;
  void on_update(const Update& update) override;

 private:
  std::filesystem::path file_;
  std::vector<Scene> scenes_;
  SceneId active_;
};

}  // namespace obsunix::app
