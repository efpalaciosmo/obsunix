#pragma once

#include <cstdint>
#include <mutex>
#include <optional>

#include "obsunix/media.hpp"

namespace obsunix {

// Hands the composed preview from the media engine to the UI. Holds only the
// newest frame: if the UI has not taken the previous one, publishing replaces
// it and counts a drop. Neither side ever blocks on the other for more than a
// brief critical section, and a slow UI never slows the media engine or the
// outputs. Thread-safe.
class PreviewMailbox {
 public:
  void publish(VideoFrame frame);

  // Returns the newest frame not yet taken, or nothing.
  std::optional<VideoFrame> take();

  // Frames replaced before the UI took them.
  std::uint64_t dropped() const;

 private:
  mutable std::mutex mutex_;
  std::optional<VideoFrame> latest_;
  std::uint64_t dropped_ = 0;
};

}  // namespace obsunix
