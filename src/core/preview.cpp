#include "obsunix/preview.hpp"

namespace obsunix {

void PreviewMailbox::publish(VideoFrame frame) {
  std::optional<VideoFrame> replaced;  // destroyed outside the lock
  {
    std::lock_guard lock(mutex_);
    if (latest_) ++dropped_;
    replaced = std::move(latest_);
    latest_ = std::move(frame);
  }
}

std::optional<VideoFrame> PreviewMailbox::take() {
  std::lock_guard lock(mutex_);
  std::optional<VideoFrame> out = std::move(latest_);
  latest_.reset();
  return out;
}

std::uint64_t PreviewMailbox::dropped() const {
  std::lock_guard lock(mutex_);
  return dropped_;
}

}  // namespace obsunix
