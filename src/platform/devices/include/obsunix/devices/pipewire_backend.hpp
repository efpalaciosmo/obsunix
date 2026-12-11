#pragma once

#include <memory>

#include "obsunix/devices/backend.hpp"
#include "obsunix/devices/camera_portal.hpp"
#include "obsunix/devices/devices.hpp"
#include "obsunix/media.hpp"

namespace obsunix::devices {

// Microphone: audio sources of the desktop's PipeWire (the default socket; a
// sandbox needs access to it, see packaging/flatpak). Delivers 48 kHz stereo
// float blocks; PipeWire converts whatever the device produces.
std::shared_ptr<DeviceBackend> make_pipewire_microphone_backend(const Clock& clock);

// Captures what an output plays (its monitor).
std::shared_ptr<DeviceBackend> make_pipewire_system_audio_backend(const Clock& clock);

// Camera: video sources reached through the Camera portal. `portal` may be
// null (no GIO); outside a sandbox the backend then falls back to the default
// PipeWire socket, inside one the camera is unavailable. Delivers BGRA frames;
// PipeWire converts whatever the camera produces.
std::shared_ptr<DeviceBackend> make_pipewire_camera_backend(const Clock& clock,
                                                            std::shared_ptr<CameraPortal> portal,
                                                            CameraOptions options = {});

}  // namespace obsunix::devices
