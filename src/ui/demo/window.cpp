// Interactive demo: the real studio window on a fake core. Screen, camera and
// microphone opens succeed, the recording and the stream start and stop
// immediately, and a test card plays as the preview. Nothing is captured,
// encoded, or sent anywhere.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

#include <spawn.h>
#include <sys/wait.h>

#include "rig.hpp"
#include "studio.hpp"

extern char** environ;

namespace obsunix::ui::demo {

int run_demo_window(bool deny_screen) {
  SteadyClock clock;
  FakeBackends fakes;
  fakes.screen.mode = deny_screen ? FakeCapture::Mode::Deny : FakeCapture::Mode::Succeed;
  fakes.camera.mode = FakeCapture::Mode::Succeed;
  fakes.microphone.mode = FakeCapture::Mode::Succeed;
  fakes.recording.auto_start = true;
  fakes.recording.auto_finalize = true;
  fakes.streaming.auto_live = true;
  fakes.streaming.auto_stop = true;
  fakes.camera.available = {Rig::device(SourceSlot::Camera, "cam:front", "Integrated Camera"),
                            Rig::device(SourceSlot::Camera, "cam:usb", "Logitech BRIO")};
  fakes.microphone.available = {Rig::device(SourceSlot::Microphone, "mic:usb", "Blue Yeti"),
                                Rig::device(SourceSlot::Microphone, "mic:builtin", "Built-in Audio")};

  Core core(fakes.adapters(), clock);
  PreviewMailbox mailbox;

  std::atomic<bool> stop{false};
  std::jthread producer([&](std::stop_token) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!stop) {
      const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      mailbox.publish(test_card(640, 360, t, clock.now()));
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
  });

  StudioConfig config;
  config.hooks.open_folder = [](const std::filesystem::path& folder) {
    const std::string path = folder.string();
    const char* argv[] = {"xdg-open", path.c_str(), nullptr};
    pid_t pid = 0;
    if (posix_spawnp(&pid, "xdg-open", nullptr, nullptr, const_cast<char* const*>(argv), environ) == 0) {
      std::thread([pid] { int status; waitpid(pid, &status, 0); }).detach();
    }
  };
  const auto t0 = std::chrono::steady_clock::now();
  config.mic_level = [t0]() -> std::optional<float> {
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return static_cast<float>(0.45 + 0.4 * std::sin(t * 3.1) * std::sin(t * 0.7));
  };

  const auto exit = run_studio(core, clock, mailbox, config);
  stop = true;
  core.shutdown();
  if (!exit.ok) {
    std::fprintf(stderr, "obsunix-studio-demo: %s\n", exit.error.c_str());
    return 1;
  }
  return 0;
}

}  // namespace obsunix::ui::demo
