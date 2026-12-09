#pragma once

// Connects to a PipeWire video node through an authorized remote and delivers
// frames. The PipeWire objects stay inside the implementation.
//
// Threading: callbacks arrive on the receiver's media thread and must be short.
// Destroying a receiver disconnects it; once the destructor returns no further
// callback runs. A receiver must not be destroyed from inside its own callback.

#include <cstdint>
#include <memory>
#include <string>

#include "obsunix/media.hpp"
#include "obsunix/screencast/unique_fd.hpp"
#include "obsunix/types.hpp"

namespace obsunix::screencast {

// The format the stream actually negotiated, and how its storage is laid out.
struct StreamFormat {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  PixelFormat pixel_format = PixelFormat::Bgra8;
  // True for BGRx/RGBx: the fourth byte carries no alpha and is padding.
  bool padding_alpha = false;
  std::string description;  // e.g. "BGRx 1920x1080, memory-backed"
};

class StreamListener {
 public:
  virtual ~StreamListener() = default;
  // The stream negotiated a format and is streaming. Called once.
  virtual void connected(const StreamFormat& format) = 0;
  // A frame in the negotiated format. The storage is owned by the frame.
  virtual void frame(const VideoFrame& frame) = 0;
  // The stream ended or broke. `kind` is InputLost for a node that went away
  // and Unavailable or Internal when the connection could not be made.
  virtual void ended(Reason reason) = 0;
};

class StreamReceiver {
 public:
  virtual ~StreamReceiver() = default;
  // Takes the remote descriptor and starts connecting to `node_id`. Results go
  // to `listener`, which the receiver holds weakly.
  virtual void connect(UniqueFd remote, std::uint32_t node_id,
                       std::weak_ptr<StreamListener> listener) = 0;
};

class StreamReceiverFactory {
 public:
  virtual ~StreamReceiverFactory() = default;
  // Never null. A build without PipeWire returns a receiver that reports
  // ended(Unavailable) from connect().
  virtual std::shared_ptr<StreamReceiver> create() = 0;
};

}  // namespace obsunix::screencast
