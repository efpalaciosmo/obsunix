#pragma once

// The seam between the device adapter and whatever delivers camera frames or
// microphone blocks. The PipeWire implementation lives behind it; tests use a
// fake. One backend serves one slot (camera or microphone).
//
// Threading: listener callbacks arrive on the backend's media thread and must
// be short. Destroying a DeviceStream stops delivery: once its destructor
// returns no further callback runs. A stream must not be destroyed from inside
// one of its own callbacks.

#include <memory>
#include <string>
#include <vector>

#include "obsunix/media.hpp"
#include "obsunix/types.hpp"

namespace obsunix::devices {

// Device id of "whatever the desktop considers the default". Always listed
// first; for the microphone it keeps following the default, for the camera it
// is the first camera.
inline constexpr const char* kDefaultDevice = "default";

struct DeviceInfo {
  std::string id;     // stable: the PipeWire node name, or kDefaultDevice
  std::string label;  // user-visible
  bool operator==(const DeviceInfo&) const = default;
};

class DeviceListener {
 public:
  virtual ~DeviceListener() = default;
  // The stream is delivering. `label` names the device actually in use.
  virtual void opened(std::string label) = 0;
  virtual void video(const VideoFrame& frame) = 0;
  // Raw interleaved float samples; the media engine applies gain and mute.
  virtual void audio(const AudioBlock& block) = 0;
  // The stream could not start (before opened) or the device went away (after
  // it). `reason.kind` says which of PermissionDenied, Unavailable, InputLost.
  virtual void ended(Reason reason) = 0;
};

class DeviceStream {
 public:
  virtual ~DeviceStream() = default;
};

class DeviceBackend {
 public:
  virtual ~DeviceBackend() = default;
  // Quick; may be cached. Empty when nothing is available.
  virtual std::vector<DeviceInfo> list() = 0;
  // Starts delivering from `device_id`. Never blocks on the user or the
  // device: the outcome is reported to `listener`, which is held weakly.
  // Never returns null.
  virtual std::shared_ptr<DeviceStream> open(const std::string& device_id,
                                             std::weak_ptr<DeviceListener> listener) = 0;
};

}  // namespace obsunix::devices
