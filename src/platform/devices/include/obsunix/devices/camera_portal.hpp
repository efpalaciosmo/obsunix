#pragma once

// The XDG Camera portal: asks the desktop whether this application may use the
// camera and hands back a PipeWire remote that shows only camera nodes. It is
// the only camera path inside a sandbox, and works for unsandboxed processes
// too. Needs GIO; a build without it has no portal (make_gdbus_camera_portal
// returns null).

#include <atomic>
#include <expected>
#include <memory>

#include "obsunix/types.hpp"

namespace obsunix::devices {

class CameraPortal {
 public:
  virtual ~CameraPortal() = default;

  // Whether the desktop reports a camera. Quick; cached after the first call.
  virtual bool camera_present() = 0;

  // Requests access (the desktop may show a prompt the first time and then
  // remembers the answer) and opens a PipeWire remote. Blocks until the user
  // answers, so it must not run on the core thread; polls `cancel` and gives up
  // when it is set. On success the caller owns the returned descriptor.
  // Failures: PermissionDenied (refused), Unavailable (no portal, no camera),
  // Cancelled.
  virtual std::expected<int, Reason> open_remote(const std::atomic<bool>& cancel) = 0;
};

std::unique_ptr<CameraPortal> make_gdbus_camera_portal();

}  // namespace obsunix::devices
