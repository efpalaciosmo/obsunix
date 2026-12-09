#include "studio.hpp"

namespace obsunix::ui {

bool studio_window_available() { return false; }

StudioExit run_studio(Core&, const Clock&, PreviewMailbox&, const StudioConfig&) {
  return {false,
          "This build has no Wayland window: wayland-client, wayland-egl, egl, xkbcommon, FreeType "
          "and fontconfig are required."};
}

}  // namespace obsunix::ui
