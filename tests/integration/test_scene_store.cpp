// Saved scenes survive reopening the application.

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "composition.hpp"
#include "obsunix/testing/headless_client.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "scene_store.hpp"

using namespace obsunix;
using namespace obsunix::app;
using obsunix::testing::HeadlessClient;

namespace {

struct Folder {
  Folder() {
    auto name = (std::filesystem::temp_directory_path() / "obsunix-scenes-XXXXXX").string();
    if (const auto* created = ::mkdtemp(name.data())) path = created;
  }
  ~Folder() {
    std::error_code error;
    if (!path.empty()) std::filesystem::remove_all(path, error);
  }
  std::filesystem::path path;
};

std::unique_ptr<Composition> open_app(const std::filesystem::path& file) {
  CompositionOptions options;
  options.desktop_backends = false;
  options.scene_file = file;
  return Composition::create(std::move(options));
}

}  // namespace

OBSUNIX_TEST(scenes_and_their_composition_are_still_there_after_reopening) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto file = folder.path / "config" / "scenes.conf";
  SceneState saved;
  {
    auto app = open_app(file);
    HeadlessClient client(app->core());
    client.issue(RenameScene{client.state().scene.active, "Empezamos pronto"});
    client.issue(SetLayout{Layout::CameraOnly});
    client.issue(DuplicateScene{client.state().scene.active, "En directo"});
    const auto live = client.state().scene.active;
    client.issue(SetLayout{Layout::ScreenWithCameraOverlay});
    client.issue(SetLayer{live, CanvasId::Vertical, SourceSlot::Camera,
                          {0.125f, -0.25f, 0.75f, 0.5f}, false});
    client.issue(SetLayerOnTop{live, CanvasId::Vertical, SourceSlot::Screen, true});
    saved = client.state().scene;
  }
  auto app = open_app(file);
  const auto restored = app->core().snapshot().scene;
  CHECK_EQ(restored.scenes, saved.scenes);
  CHECK_EQ(restored.active, saved.active);
}

OBSUNIX_TEST(a_damaged_scene_file_is_kept_aside) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto file = folder.path / "scenes.conf";
  std::ofstream(file) << "something else\n";
  CHECK(load_scenes(file).scenes.empty());
  CHECK(std::filesystem::exists(folder.path / "scenes.conf.bak"));
  auto app = open_app(file);
  CHECK_EQ(app->core().snapshot().scene.scenes.size(), 1u);
}
