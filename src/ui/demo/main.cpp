// obsunix-studio-demo: the studio against a fake core, with no capture,
// encoding, or output backends.
//
//   obsunix-studio-demo --list
//   obsunix-studio-demo --dump DIR [--scale N] [--size WxH] [--only NAME] [--theme dark|light|desktop]   PNG per state
//   obsunix-studio-demo --window [--deny-screen]               interactive (Wayland)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "rig.hpp"
#ifdef OBSUNIX_UI_HAVE_PORTALS
#include "appearance_portal.hpp"
#endif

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
  r.open(SourceSlot::SystemAudio, "Default output");
  r.core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  r.pump();
  r.ctl.set_mic_level(0.55f);
  r.ctl.set_system_level(0.35f);
}

// "Empezamos pronto" (camera only) and "En directo" (screen with the camera on
// a corner, and stacked on the vertical canvas). Returns the second id.
SceneId two_scenes(Rig& r) {
  const auto first = r.ctl.snapshot().scene.active;
  r.core.submit(RenameScene{first, "Empezamos pronto"});
  r.core.submit(SetLayout{Layout::CameraOnly});
  r.core.submit(DuplicateScene{first, "En directo"});
  r.pump();
  const auto live = r.ctl.snapshot().scene.active;
  r.core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  r.core.submit(SetLayer{live, CanvasId::Vertical, SourceSlot::Screen, {0.0f, 0.06f, 1.0f, 0.34f}, true});
  r.core.submit(SetLayer{live, CanvasId::Vertical, SourceSlot::Camera, {-0.15f, 0.45f, 1.3f, 0.5f}, true});
  r.pump();
  return live;
}

// Three destinations: one live, one reconnecting, one rejected.
void three_destinations(Rig& r) {
  const auto a = r.add_destination("Twitch", "rtmps://live.twitch.example/app");
  const auto b = r.add_destination("YouTube", "rtmp://a.rtmp.youtube.example/live2");
  const auto c = r.add_destination("TikTok", "rtmps://push.tiktok.example:443/stage", CanvasId::Vertical);
  r.core.submit(StartBroadcast{});
  r.pump();
  r.fakes.streaming.live(r.session_of(a));
  r.fakes.streaming.live(r.session_of(b));
  r.fakes.streaming.fail(r.session_of(c),
                         {ErrorKind::OutputFailed, "The destination rejected the stream key."});
  r.pump();
  r.advance(std::chrono::seconds(125));
  r.core.stream_events().reconnecting(
      r.session_of(b), {ErrorKind::OutputFailed, "The connection was lost. Trying again."});
  r.pump();
}

std::vector<Scenario> scenarios() {
  return {
      {"idle", "nothing selected; layer boxes without a picture",
       [](Rig&) {}},
      {"previewing", "window + camera + mic, screen + camera preset, nothing running",
       [](Rig& r) {
         base_scene(r);
         r.feed_preview(1.0);
       }},
      {"scenes", "two saved scenes with different compositions",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.feed_preview(1.5);
       }},
      {"overlays", "a text and a second line over the picture, the first selected",
       [](Rig& r) {
         base_scene(r);
         const auto scene = r.ctl.snapshot().scene.active;
         r.core.submit(AddOverlay{scene, OverlayKind::Text, "Live from my desk", TextColor::White, true});
         r.core.submit(AddOverlay{scene, OverlayKind::Text, "@obsunix", TextColor::Orange, false});
         r.core.submit(AddOverlay{scene, OverlayKind::Image, "/nowhere/channel logo.png"});
         r.pump();
         const auto first = r.ctl.snapshot().scene.active_scene()->overlays.front().id;
         r.click(control(Action::SelectOverlay, first));
         r.feed_preview(1.5);
       }},
      {"overlay-editor", "writing a text overlay",
       [](Rig& r) {
         base_scene(r);
         r.click(control(Action::AddTextOverlay));
         r.ctl.text_input("Starting soon");
         r.feed_preview(1.5);
       }},
      {"chat", "live, reading the Twitch chat",
       [](Rig& r) {
         base_scene(r);
         r.go_live();
         auto& twitch = r.accounts.account(Platform::Twitch);
         twitch.sign_in = SignInState::SignedIn;
         twitch.user_name = "obsunix";
         twitch.chat = ChatLink::Connected;
         r.accounts.state.chat = {
             {1, Platform::Twitch, "ana_m", "hello from Madrid!", false, "1", "ana_m"},
             {2, Platform::Twitch, "Bo", "the new overlay looks great, how long did it take you to set it all up?", false, "2", "bo"},
             {3, Platform::Twitch, "obsunix", "about five minutes", true, "3", "obsunix"},
         };
         r.accounts.publish();
         r.ctl.poll_accounts();
         r.click(control(Action::BroadcastTab, std::int64_t{1}));
         r.feed_preview(3.0);
       }},
      {"sign-in", "waiting for the Twitch code to be entered",
       [](Rig& r) {
         auto& twitch = r.accounts.account(Platform::Twitch);
         twitch.sign_in = SignInState::WaitingForUser;
         twitch.user_code = "ABCD-1234";
         twitch.verification_url = "https://www.twitch.tv/activate";
         r.accounts.publish();
         r.ctl.poll_accounts();
         r.click(control(Action::BroadcastTab, std::int64_t{1}));
         r.click(control(Action::OpenAccounts));
       }},
      {"sign-in-youtube", "the YouTube application credentials",
       [](Rig& r) {
         r.click(control(Action::BroadcastTab, std::int64_t{1}));
         r.click(control(Action::OpenAccounts));
         r.click(control(Action::AccountsPlatform, Platform::YouTube));
       }},
      {"signed-in-youtube", "signed in to YouTube, without its destination",
       [](Rig& r) {
         auto& youtube = r.accounts.account(Platform::YouTube);
         youtube.sign_in = SignInState::SignedIn;
         youtube.user_name = "My Channel";
         youtube.title = "Building a studio";
         youtube.info_note = "A broadcast is created when you go live.";
         r.accounts.publish();
         r.ctl.poll_accounts();
         r.click(control(Action::BroadcastTab, std::int64_t{1}));
         r.click(control(Action::OpenAccounts));
       }},
      {"panels", "toggle panels and reset the workspace",
       [](Rig& r) {
         base_scene(r);
         r.feed_preview(1.0);
         r.click(control(Action::Panels));
         r.click(control(Action::TogglePanel, Mixer));
       }},
      {"fullscreen", "only the vertical program picture",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.feed_preview(1.5);
         r.click(control(Action::EditCanvas, CanvasId::Vertical));
         r.click(control(Action::Fullscreen));
       }},
      {"platforms", "destination icons and canvas indicators with fake outputs",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.feed_preview(1.0);
         for (std::size_t i = 1; i < kStreamServices.size(); ++i) {
           r.add_destination(kStreamServices[i].name, kStreamServices[i].endpoint);
         }
         r.add_destination("TikTok", "rtmps://demo.tiktok.com/live", CanvasId::Vertical);
       }},
      {"vertical-editing", "editing the vertical canvas, camera selected",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.click(control(Action::EditCanvas, CanvasId::Vertical));
         r.click(control(Action::SelectLayer, SourceSlot::Camera));
         r.feed_preview(1.5);
       }},
      {"boxes-only", "sources active but no preview frames: the editor shows the boxes",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.click(control(Action::SelectLayer, SourceSlot::Camera));
       }},
      {"recording", "recording with elapsed time",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.advance(std::chrono::seconds(83));
         r.feed_preview(2.0);
       }},
      {"live", "broadcasting to one destination",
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
      {"destinations", "three destinations: live, reconnecting, failed",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.start_recording();
         three_destinations(r);
         r.feed_preview(4.0);
       }},
      {"connecting", "destination connecting: pending, still stoppable",
       [](Rig& r) {
         base_scene(r);
         r.add_destination("Twitch");
         r.core.submit(StartBroadcast{});
         r.pump();
         r.feed_preview(5.0);
       }},
      {"destination-editor", "editing a destination: the stored key is never shown",
       [](Rig& r) {
         base_scene(r);
         const auto id = r.add_destination("YouTube", "rtmp://a.rtmp.youtube.example/live2");
         r.click(control(Action::EditDestination, id));
         r.feed_preview(5.0);
       }},
      {"destination-add", "adding a destination with a typed key shown as bullets",
       [](Rig& r) {
         base_scene(r);
         r.click(control(Action::AddDestination));
         r.ctl.text_input("TikTok");
         r.ctl.key_press({Key::Tab});
         r.ctl.text_input("rtmps://push.tiktok.example/stage");
         r.ctl.key_press({Key::Tab});
         r.ctl.text_input("not-a-real-key");
         r.click(control(Action::DestinationCanvas, CanvasId::Vertical));
         r.ctl.key_press({Key::Tab, true});
         r.feed_preview(5.0);
       }},
      {"scene-prompt", "naming a new scene",
       [](Rig& r) {
         base_scene(r);
         r.click(control(Action::NewScene));
         r.ctl.text_input("Pausa");
         r.feed_preview(5.0);
       }},
      {"scene-remove", "confirming a scene removal while recording",
       [](Rig& r) {
         base_scene(r);
         two_scenes(r);
         r.start_recording();
         r.click(control(Action::RemoveScene));
         r.feed_preview(5.0);
       }},
      {"many", "lists longer than their cards are paged",
       [](Rig& r) {
         base_scene(r);
         for (int i = 2; i <= 14; ++i) {
           r.core.submit(CreateScene{"Scene " + std::to_string(i)});
         }
         for (int i = 1; i <= 8; ++i) r.add_destination(("Destination " + std::to_string(i)).c_str());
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
      {"recording-failed", "unwritable location with a partial file",
       [](Rig& r) {
         base_scene(r);
         r.start_recording("/mnt/full");
         r.fakes.recording.fail(r.fakes.recording.last_session(),
                                {ErrorKind::OutputFailed, "No space left on the device."},
                                std::filesystem::path("/mnt/full/recording-1.mkv.part"));
         r.pump();
         three_destinations(r);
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
       [](Rig& r) { r.click(control(Action::ChooseSource, SourceSlot::Camera)); }},
      {"close-dialog", "closing with a recording active",
       [](Rig& r) {
         base_scene(r);
         r.start_recording();
         r.ctl.request_close();
         r.feed_preview(8.0);
       }},
      {"youtube-review", "review a YouTube broadcast before going live",
       [](Rig& r) {
         base_scene(r);
         auto& youtube = r.accounts.account(Platform::YouTube);
         youtube.sign_in = SignInState::SignedIn;
         youtube.next_broadcast = {"Building a studio", "Today we set up a microphone and camera.\nBring your questions!", Visibility::Unlisted};
         r.accounts.publish();
         r.ctl.poll_accounts();
         r.add_destination(kYouTubeDestination);
         r.click(control(Action::ToggleBroadcast));
         r.feed_preview(6.0);
       }},
      {"preflight", "go-live check: muted microphone and a camera layer without a camera",
       [](Rig& r) {
         base_scene(r);
         r.add_destination("Twitch");
         r.core.submit(SetMicMuted{true});
         r.core.submit(RemoveSource{SourceSlot::Camera});
         r.pump();
         r.click(control(Action::ToggleBroadcast));
         r.feed_preview(6.0);
       }},
      {"notice", "core refused a command; reason shown",
       [](Rig& r) {
         base_scene(r);
         r.core.submit(SetRecordingLocation{"/home/me/Videos"});
         r.pump();
         r.core.submit(RemoveSource{SourceSlot::Screen});
         r.core.submit(RemoveSource{SourceSlot::Camera});
         r.click(control(Action::ToggleRecording));
       }},
      {"video-settings", "resolution, frame rate and bitrate",
       [](Rig& r) {
         base_scene(r);
         r.core.submit(SetVideoSettings{VideoSettings{Resolution::P1080, 60, 0}});
         r.pump();
         r.click(control(Action::OpenVideo));
         r.feed_preview(5.0);
       }},
      {"keyboard-focus", "Tab focus ring on the horizontal canvas",
       [](Rig& r) {
         base_scene(r);
         const auto target = control(Action::Canvas, CanvasId::Horizontal);
         for (int i = 0; i < 80 && r.ctl.focus() != target; ++i) r.ctl.key_press({Key::Tab});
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
               "       obsunix-studio-demo --dump DIR [--scale N] [--size WxH] [--only NAME] [--theme dark|light|desktop]\n"
               "       obsunix-studio-demo --window [--deny-screen]\n"
               "       obsunix-studio-demo --gl-dump DIR [--scale N] [--only NAME]   offscreen GLES check\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string dump_dir, only, gl_dir, appearance;
  float scale = 1.0f;
  Size size{1280, 800};
  bool list = false, window = false, deny_screen = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--list") list = true;
    else if (a == "--window") window = true;
    else if (a == "--deny-screen") deny_screen = true;
    else if (a == "--dump" && i + 1 < argc) dump_dir = argv[++i];
    else if (a == "--gl-dump" && i + 1 < argc) gl_dir = argv[++i];
    else if (a == "--scale" && i + 1 < argc) scale = std::strtof(argv[++i], nullptr);
    else if (a == "--size" && i + 1 < argc) {
      char* rest = nullptr;
      size.w = std::strtof(argv[++i], &rest);
      size.h = *rest == 'x' ? std::strtof(rest + 1, nullptr) : 0;
      if (size.w < 1 || size.h < 1) return usage();
    }
    else if (a == "--theme" && i + 1 < argc) appearance = argv[++i];
    else if (a == "--only" && i + 1 < argc) only = argv[++i];
    else return usage();
  }

  if (!appearance.empty() && dump_dir.empty()) return usage();
  if (list) {
    for (const auto& s : scenarios()) std::printf("%-20s %s\n", s.name, s.what);
    return 0;
  }

  if (!dump_dir.empty()) {
    auto colors = theme::kDefault;
    if (appearance == "desktop") {
#ifdef OBSUNIX_UI_HAVE_PORTALS
      colors = AppearancePortal().poll();
      std::printf("Desktop accent #%02x%02x%02x\n", colors.accent.r, colors.accent.g, colors.accent.b);
#else
      std::fprintf(stderr, "this build has no desktop settings portal support\n");
      return 1;
#endif
    } else if (appearance == "light") {
      colors = theme::palette(true);
    } else if (!appearance.empty() && appearance != "dark") {
      return usage();
    }
    std::filesystem::create_directories(dump_dir);
    int written = 0;
    for (const auto& s : scenarios()) {
      if (!only.empty() && only != s.name) continue;
      Rig rig;
      if (!rig.font) std::fprintf(stderr, "warning: no font found; text will be missing\n");
      rig.palette = colors;
      rig.scale = scale;
      rig.size = size;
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
