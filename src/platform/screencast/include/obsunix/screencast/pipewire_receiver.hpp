#pragma once

// StreamReceiver over libpipewire. Compiled only when libpipewire-0.3 is found.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "obsunix/media.hpp"
#include "obsunix/screencast/stream_receiver.hpp"

namespace obsunix::screencast {

// Frames come from linear DMA-BUFs or shared memory (SPA_DATA_MemPtr / MemFd),
// whichever the compositor offers. They are copied into memory of their own,
// except DMA-BUF frames while `direct` answers true: then the frame refers to
// the compositor's buffer, which is given back when the last copy of the frame
// is gone. `direct` is asked per frame on the receiver's thread.
//
// `clock` supplies the timestamp when a buffer carries none; it must outlive the
// receivers. `max_fps` (30 when null) is the rate offered to the compositor,
// read when a receiver connects.
std::shared_ptr<StreamReceiverFactory> make_pipewire_receiver_factory(
    const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps = {},
    std::function<bool()> direct = {});

}  // namespace obsunix::screencast
