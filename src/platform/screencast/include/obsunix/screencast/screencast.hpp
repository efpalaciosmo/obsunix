#pragma once

// Entry point for P7: the screen-capture adapter wired to the real desktop
// (GDBus portal client and PipeWire receiver) where they are built in.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"

namespace obsunix::screencast {

struct BackendSupport {
  bool portal = false;    // built with GIO: the XDG ScreenCast flow can run
  bool pipewire = false;  // built with libpipewire: frames can be received
};

// What this build can do. When either part is missing, the adapter returned by
// make_desktop_screencast_adapter still works as a CaptureAdapter and reports
// failed(Unavailable) with a message naming the missing part.
BackendSupport backend_support() noexcept;

// `sink` receives frames of opened sessions (may be null). `clock` supplies a
// timestamp for frames whose buffers carry none and must outlive the adapter.
// `max_fps` (30 when null) is read each time a stream connects: raising it
// affects sources selected afterwards. While `direct` answers true the sink can
// read DMA-BUF frames on the GPU, so they are not copied into memory first.
std::unique_ptr<CaptureAdapter> make_desktop_screencast_adapter(
    VideoSink* sink, const Clock& clock,
    std::shared_ptr<const std::atomic<std::uint32_t>> max_fps = {},
    std::function<std::string()> parent_window = {}, std::function<bool()> direct = {});

}  // namespace obsunix::screencast
