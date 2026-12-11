#pragma once

#include <memory>
#include <optional>

#include "obsunix/adapters.hpp"
#include "obsunix/devices/backend.hpp"

namespace obsunix::devices {

struct DeviceAdapterDeps {
  SourceSlot slot = SourceSlot::Microphone;  // Camera, Microphone or SystemAudio
  std::shared_ptr<DeviceBackend> backend;
  VideoSink* video = nullptr;  // camera frames go here
  AudioSink* audio = nullptr;  // microphone and system audio blocks go here
};

// CaptureAdapter for the camera, microphone or system audio slot. Replacing a device
// keeps the previous one delivering until the new one is open (the core closes
// the old session then); a device that goes away is reported as `lost` for its
// own session only.
class DeviceAdapter : public CaptureAdapter {
 public:
  // Audio input level in 0..1 (peak, roughly -60..0 dBFS, with a short
  // decay), taken before gain and mute so the user can set the gain by it.
  // Empty when no microphone is open. Cheap; meant to be polled for drawing.
  virtual std::optional<float> level() = 0;
};

std::unique_ptr<DeviceAdapter> make_device_adapter(DeviceAdapterDeps deps);

}  // namespace obsunix::devices
