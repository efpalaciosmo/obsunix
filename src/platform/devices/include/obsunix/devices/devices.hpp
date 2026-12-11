#pragma once

// P2 entry points for the application (P7): the camera and the microphone of
// the desktop, as CaptureAdapters for the core.
//
//   auto mic = devices::make_desktop_microphone_adapter(audio_sink, clock);
//   auto cam = devices::make_desktop_camera_adapter(video_sink, clock);
//
// Both build everywhere. Without libpipewire an open fails with an Unavailable
// reason that names what is missing; without GIO the camera needs a build with
// the camera portal to work inside a sandbox.

#include <memory>

#include "obsunix/devices/device_adapter.hpp"

namespace obsunix::devices {

struct BackendSupport {
  bool pipewire = false;  // microphone and camera streams
  bool portal = false;    // the Camera portal (GIO)
};
BackendSupport backend_support() noexcept;

struct CameraOptions {
  // Mirror the picture left to right. The adapter never flips on its own: a
  // camera that delivers a mirrored image (some webcams do, in firmware) needs
  // this to show what it sees the way a viewer would.
  bool flip_horizontal = false;
};

std::unique_ptr<DeviceAdapter> make_desktop_microphone_adapter(AudioSink& sink, const Clock& clock);
// What the computer plays: the monitor of an output (PipeWire sink).
std::unique_ptr<DeviceAdapter> make_desktop_system_audio_adapter(AudioSink& sink,
                                                                 const Clock& clock);
std::unique_ptr<DeviceAdapter> make_desktop_camera_adapter(VideoSink& sink, const Clock& clock,
                                                           CameraOptions options = {});

}  // namespace obsunix::devices
