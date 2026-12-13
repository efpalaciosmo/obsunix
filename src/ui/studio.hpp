#pragma once

// The native studio window: a Wayland client with an EGL/GLES surface, input
// through xkbcommon, and a UI that talks to the core only through commands and
// state. P7 calls run_studio() from the application entry point.
//
//   Core core(adapters, clock);
//   PreviewMailbox preview;          // horizontal canvas
//   PreviewMailbox vertical;         // vertical canvas (optional)
//   ... wire the media engine to both ...
//   StudioConfig config;
//   config.vertical_preview = &vertical;
//   auto exit = obsunix::ui::run_studio(core, clock, preview, config);
//   core.shutdown();                 // outputs are idle by then (see below)
//
// run_studio() subscribes to the core, installs the core's wake handler, and
// pumps the core on the calling thread. It returns when the user closes the
// window and no output is active; with an output running, closing first offers
// to keep the studio open or to stop the outputs and close once they finish.

#include <expected>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>

#include "controller.hpp"
#include "draw.hpp"
#include "theme.hpp"
#include "obsunix/core.hpp"
#include "obsunix/parent_window.hpp"
#include "obsunix/preview.hpp"

namespace obsunix::ui {

struct StudioConfig {
  std::string title = "OBSUnix";
  std::string app_id = "org.obsunix.OBSUnix";  // desktop file id; P8 may change it
  Size initial_size{1280, 800};
  std::string font_family = theme::kFontFamily;
  StudioHooks hooks;
  // Runs on the file chooser's worker with the selected file and save folder.
  std::function<std::expected<std::filesystem::path, std::string>(
      const std::filesystem::path&, const std::filesystem::path&, std::stop_token)> recover;
  // Polled while the window redraws; the microphone's input level in 0..1.
  std::function<std::optional<float>()> mic_level;
  // The same for the system audio.
  std::function<std::optional<float>()> system_level;
  // Where the media engine publishes the vertical canvas. Null: the studio
  // draws the vertical layer boxes without a picture. Must outlive run_studio.
  PreviewMailbox* vertical_preview = nullptr;
  // Filled with the window's portal identifier while the window is up (empty on
  // a compositor without xdg-foreign). Null: nobody needs it.
  ParentWindow* parent_window = nullptr;
};

struct StudioExit {
  bool ok = true;
  std::string error;  // why the window could not start or had to stop
};

// True when this build includes the Wayland window.
bool studio_window_available();

StudioExit run_studio(Core& core, const Clock& clock, PreviewMailbox& preview,
                      const StudioConfig& config);

}  // namespace obsunix::ui
