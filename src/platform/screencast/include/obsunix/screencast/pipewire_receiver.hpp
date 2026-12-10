#pragma once

// StreamReceiver over libpipewire. Compiled only when libpipewire-0.3 is found.

#include <atomic>
#include <cstdint>
#include <memory>

#include "obsunix/media.hpp"
#include "obsunix/screencast/stream_receiver.hpp"

namespace obsunix::screencast {

// Frames use shared memory (SPA_DATA_MemPtr / MemFd); DMA-BUF is not offered,
// so the compositor falls back to memory buffers. `clock` supplies the
// timestamp when a buffer carries none; it must outlive the receivers.
// `max_fps` (30 when null) is the rate offered to the compositor, read when a
// receiver connects.
std::shared_ptr<StreamReceiverFactory> make_pipewire_receiver_factory(
    const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps = {});

}  // namespace obsunix::screencast
