#pragma once

// Pictures chosen for image overlays are copied into the application's data
// folder: a sandbox's access to the chosen file does not last, and a moved or
// edited original must not change a saved scene.

#include <filesystem>

namespace obsunix::app {

// $XDG_DATA_HOME/obsunix/overlays, or the same under ~/.local/share.
std::filesystem::path default_overlay_folder();

// Copies a PNG or JPEG into `folder`, under a name derived from its contents,
// and returns the copy's path. Empty when it is not a picture that can be drawn
// or cannot be copied.
std::filesystem::path import_overlay_image(const std::filesystem::path& file,
                                           const std::filesystem::path& folder);

}  // namespace obsunix::app
