#pragma once

#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

#include "obsunix/media.hpp"

namespace obsunix::screencast {

// Keeps one spare copy buffer per receiver. Each published frame has its own
// storage object, so the buffer cannot be reused until the last reader leaves.
class ScreenFramePool {
 public:
  std::shared_ptr<const FrameStorage> copy(std::span<const std::byte> pixels) {
    auto bytes = state_->take(pixels.size());
    if (!bytes) bytes = std::make_unique_for_overwrite<std::byte[]>(pixels.size());
    if (!pixels.empty()) std::memcpy(bytes.get(), pixels.data(), pixels.size());
    return std::make_shared<Storage>(std::move(bytes), pixels.size(), state_);
  }

 private:
  struct State {
    std::unique_ptr<std::byte[]> take(std::size_t size) {
      std::lock_guard lock(mutex);
      if (frame_size != size) {
        spare.reset();
        frame_size = size;
      }
      return std::move(spare);
    }

    void recycle(std::unique_ptr<std::byte[]> bytes, std::size_t size) {
      std::lock_guard lock(mutex);
      if (size == frame_size && !spare) spare = std::move(bytes);
    }

    std::mutex mutex;
    std::size_t frame_size = 0;
    std::unique_ptr<std::byte[]> spare;
  };

  class Storage final : public FrameStorage {
   public:
    Storage(std::unique_ptr<std::byte[]> bytes, std::size_t size, const std::shared_ptr<State>& pool)
        : bytes_(std::move(bytes)), size_(size), pool_(pool) {}

    ~Storage() override {
      // The frame can outlive the receiver, and its last reader may be on
      // another thread. Do not keep the receiver or its spare buffer alive.
      if (auto pool = pool_.lock()) pool->recycle(std::move(bytes_), size_);
    }

    std::span<const std::byte> bytes() const noexcept override { return {bytes_.get(), size_}; }

   private:
    std::unique_ptr<std::byte[]> bytes_;
    std::size_t size_;
    std::weak_ptr<State> pool_;
  };

  std::shared_ptr<State> state_ = std::make_shared<State>();
};

}  // namespace obsunix::screencast
