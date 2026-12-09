// obsunix-studio-demo: the studio against a fake core, with no capture,
// encoding, or output backends.
//
//   obsunix-studio-demo --list
//   obsunix-studio-demo --dump DIR [--scale N] [--only NAME]   PNG per state
//   obsunix-studio-demo --window [--deny-screen]               interactive (Wayland)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "rig.hpp"

#if OBSUNIX_UI_WAYLAND
namespace obsunix::ui::demo {
int run_demo_window(bool deny_screen);
int run_gl_dump(const std::string& dir, const std::string& only, float scale);
}
#endif

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::demo;

namespace {

struct Scenario {
  const char* name;
  const char* what;
  std::function<void(Rig&)> setup;
};

void base_scene(Rig& r) {
  r.open(SourceSlot::Screen, "Terminal \xE2\x80\x94 obsunix", ShareKind::Window);
  r.open(SourceSlot::Camera, "Integrated Camera");
  r.open(SourceSlot::Microphone, "Blue Yeti");
  r.core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  r.pump();
  r.ctl.set_mic_level(0.55f);
}

std::vector<Scenario> scenarios() {
  return {
      {"idle", "nothing selected; empty preview points at Sources", [](Rig&) {}},
      {"previewing", "window + camera + mic, overlay layout, nothing running",
       [](Rig& r) {
         base_scene(r);
         r.feed_preview(1.0);
       }},
      {"recording", "recording with elapsed time",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.advance(std::chrono::seconds(83));
         r.feed_preview(2.0);
       }},
      {"live", "streaming, key masked",
       [](Rig& r) {
         base_scene(r);
         r.go_live();
         r.advance(std::chrono::seconds(754));
         r.feed_preview(3.0);
       }},
      {"live-and-recording", "both outputs running independently",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.advance(std::chrono::seconds(20));
         r.go_live();
         r.advance(std::chrono::seconds(45));
         r.ctl.set_mic_level(0.95f);
         r.feed_preview(4.0);
       }},
      {"connecting", "stream connecting: pending, still stoppable",
       [](Rig& r) {
         base_scene(r);
         r.core.submit(SetDestination{"rtmps://live.example.com/app", "demo-key"});
         r.core.submit(StartStreaming{});
         r.pump();
         r.feed_preview(5.0);
       }},
      {"finalizing", "recording finalizing: not saved yet",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.core.submit(StopRecording{});
         r.pump();
         r.feed_preview(5.0);
       }},
      {"saved", "recording saved",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.core.submit(StopRecording{});
         r.pump();
         r.fakes.recording.saved(r.fakes.recording.last_session(), "/home/me/Videos/recording-1.mkv");
         r.pump();
         r.feed_preview(5.0);
       }},
      {"stream-failed", "stream error beside the destination, recording still running",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.advance(std::chrono::seconds(300));
         r.core.submit(SetDestination{"rtmps://live.example.com/app", "demo-key"});
         r.core.submit(StartStreaming{});
         r.pump();
         r.fakes.streaming.fail(r.fakes.streaming.last_session(),
                                {ErrorKind::OutputFailed, "The destination rejected the connection."});
         r.pump();
         r.feed_preview(6.0);
       }},
      {"recording-failed", "unwritable location with a partial file",
       [](Rig& r) {
         base_scene(r);
         r.start_recording("/mnt/full");
         r.fakes.recording.fail(r.fakes.recording.last_session(),
                                {ErrorKind::OutputFailed, "No space left on the device."},
                                std::filesystem::path("/mnt/full/recording-1.mkv.part"));
         r.pump();
         r.feed_preview(6.0);
       }},
      {"window-closed", "shared window ended while the camera stays visible",
       [](Rig& r) {
         base_scene(r);
         r.fakes.screen.lose(r.fakes.screen.last_session(),
                             {ErrorKind::InputLost, "The shared window was closed."});
         r.pump();
         r.feed_preview(7.0);
       }},
      {"permission-denied", "screen share refused",
       [](Rig& r) {
         r.fakes.screen.mode = FakeCapture::Mode::Deny;
         r.core.submit(SelectSource{SourceSlot::Screen, std::nullopt});
         r.pump();
       }},
      {"camera-menu", "device menu from Choose camera",
       [](Rig& r) {
         r.layout();
         const auto id = control(Action::ChooseSource, static_cast<int>(SourceSlot::Camera));
         for (const auto& h : r.frame.hits) {
           if (h.id == id) {
             r.ctl.pointer_press(h.rect.x + 4, h.rect.y + 4);
             r.ctl.pointer_release(h.rect.x + 4, h.rect.y + 4);
           }
         }
         r.pump();
       }},
      {"close-dialog", "closing with a recording active",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.ctl.request_close();
         r.feed_preview(8.0);
       }},
      {"notice", "core refused a command; reason shown",
       [](Rig& r) {
         r.core.submit(SetRecordingLocation{"/home/me/Videos"});
         r.pump();
         r.layout();
         for (const auto& h : r.frame.hits) {
           if (h.id == control(Action::ToggleRecording)) {
             r.ctl.pointer_press(h.rect.x + 4, h.rect.y + 4);
             r.ctl.pointer_release(h.rect.x + 4, h.rect.y + 4);
           }
         }
         r.pump();
       }},
      {"keyboard-focus", "Tab focus ring on the Go live button",
       [](Rig& r) {
         base_scene(r);
         for (int i = 0; i < 40 && r.ctl.focus() != control(Action::ToggleStreaming); ++i) {
           r.ctl.key_press({Key::Tab});
         }
         r.feed_preview(9.0);
       }},
  };
}

}  // namespace

namespace obsunix::ui::demo {
void for_each_scenario(const std::function<void(const char*, const std::function<void(Rig&)>&)>& fn) {
  for (const auto& s : scenarios()) fn(s.name, s.setup);
}
}  // namespace obsunix::ui::demo

namespace {

int usage() {
  std::fprintf(stderr,
               "usage: obsunix-studio-demo --list\n"
               "       obsunix-studio-demo --dump DIR [--scale N] [--only NAME]\n"
               "       obsunix-studio-demo --window [--deny-screen]\n"
               "       obsunix-studio-demo --gl-dump DIR [--scale N] [--only NAME]   offscreen GLES check\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string dump_dir, only, gl_dir;
  float scale = 1.0f;
  bool list = false, window = false, deny_screen = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--list") list = true;
    else if (a == "--window") window = true;
    else if (a == "--deny-screen") deny_screen = true;
    else if (a == "--dump" && i + 1 < argc) dump_dir = argv[++i];
    else if (a == "--gl-dump" && i + 1 < argc) gl_dir = argv[++i];
    else if (a == "--scale" && i + 1 < argc) scale = std::strtof(argv[++i], nullptr);
    else if (a == "--only" && i + 1 < argc) only = argv[++i];
    else return usage();
  }

  if (list) {
    for (const auto& s : scenarios()) std::printf("%-20s %s\n", s.name, s.what);
    return 0;
  }

  if (!dump_dir.empty()) {
    std::filesystem::create_directories(dump_dir);
    int written = 0;
    for (const auto& s : scenarios()) {
      if (!only.empty() && only != s.name) continue;
      Rig rig;
      if (!rig.font) std::fprintf(stderr, "warning: no font found; text will be missing\n");
      rig.scale = scale;
      s.setup(rig);
      rig.ctl.tick();
      rig.current_preview();
      const auto image = rig.paint();
      const auto path = (std::filesystem::path(dump_dir) / (std::string(s.name) + ".png")).string();
      if (!write_png(path, image)) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return 1;
      }
      std::printf("%s\n", path.c_str());
      ++written;
    }
    return written > 0 ? 0 : 1;
  }

  if (!gl_dir.empty()) {
#if OBSUNIX_UI_WAYLAND
    return run_gl_dump(gl_dir, only, scale);
#else
    std::fprintf(stderr, "this build has no EGL/GLES renderer (missing libraries)\n");
    return 1;
#endif
  }

  if (window) {
#if OBSUNIX_UI_WAYLAND
    return run_demo_window(deny_screen);
#else
    (void)deny_screen;
    std::fprintf(stderr, "this build has no Wayland window support (missing libraries)\n");
    return 1;
#endif
  }
  return usage();
}
