// Saved scenes survive reopening the application.

#include <cstdlib>
#include <filesystem>
#include <fstream>

#ifdef OBSUNIX_APP_HAVE_OVERLAYS
#include <cairo.h>
#endif

#include "composition.hpp"
#include "overlay_images.hpp"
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
    client.issue(AddOverlay{live, OverlayKind::Text, "  En directo: caf\xC3\xA9 y C++  ",
                            TextColor::Orange, false});
    client.issue(AddOverlay{live, OverlayKind::Image, "/home/me/my logo.png"});
    const auto logo = client.state().scene.find(live)->overlays.back().id;
    client.issue(SetOverlayBox{live, CanvasId::Vertical, logo, {0.5f, 0.0f, 0.25f, 0.125f}, false});
    saved = client.state().scene;
    REQUIRE_EQ(saved.find(live)->overlays.size(), 2u);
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

#ifdef OBSUNIX_APP_HAVE_OVERLAYS
OBSUNIX_TEST(a_chosen_image_is_copied_and_other_files_are_refused) {
  Folder folder;
  REQUIRE(!folder.path.empty());
  const auto original = folder.path / "logo.png";
  cairo_surface_t* picture = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
  REQUIRE(cairo_surface_write_to_png(picture, original.c_str()) == CAIRO_STATUS_SUCCESS);
  cairo_surface_destroy(picture);

  const auto kept = import_overlay_image(original, folder.path / "data");
  REQUIRE(!kept.empty());
  CHECK(kept.filename() == "logo.png");
  std::filesystem::remove(original);
  CHECK(std::filesystem::exists(kept));

  const auto text = folder.path / "notes.png";
  std::ofstream(text) << "this only pretends to be a picture, it is plain text";
  CHECK(import_overlay_image(text, folder.path / "data").empty());
  CHECK(import_overlay_image(folder.path / "missing.png", folder.path / "data").empty());
}
#endif
