#pragma once

// StreamReceiver over libpipewire. Compiled only when libpipewire-0.3 is found.

#include <memory>

#include "obsunix/media.hpp"
#include "obsunix/screencast/stream_receiver.hpp"

namespace obsunix::screencast {

// Frames use shared memory (SPA_DATA_MemPtr / MemFd); DMA-BUF is not offered,
// so the compositor falls back to memory buffers. `clock` supplies the
// timestamp when a buffer carries none; it must outlive the receivers.
std::shared_ptr<StreamReceiverFactory> make_pipewire_receiver_factory(const Clock& clock);

}  // namespace obsunix::screencast
