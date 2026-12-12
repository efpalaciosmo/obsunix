#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <utility>

#include "obsunix/media.hpp"

namespace obsunix::media {

// Both orientations have the same byte count. Keep only buffers for the
// current resolution, and recycle them after the last preview/encoder reader.
class OutputPool : public std::enable_shared_from_this<OutputPool> {
 public:
  class Storage final : public FrameStorage {
   public:
    Storage(std::unique_ptr<std::byte[]> bytes, std::size_t size, std::weak_ptr<OutputPool> pool)
        : bytes_(std::move(bytes)), size_(size), pool_(std::move(pool)) {}
    ~Storage() override {
      if (auto pool = pool_.lock()) pool->give(std::move(bytes_), size_);
    }
    std::span<const std::byte> bytes() const noexcept override { return {bytes_.get(), size_}; }
    std::byte* writable() noexcept { return bytes_.get(); }

   private:
    std::unique_ptr<std::byte[]> bytes_;
    std::size_t size_;
    std::weak_ptr<OutputPool> pool_;
  };

  // Contents are unspecified: overwrite every pixel before publishing.
  std::shared_ptr<Storage> take(std::size_t size) {
    std::unique_ptr<std::byte[]> bytes;
    {
      std::lock_guard lock(mutex_);
      if (size != size_) {
        while (count_) spare_[--count_].reset();
        size_ = size;
      }
      if (count_) bytes = std::move(spare_[--count_]);
    }
    if (!bytes) bytes = std::make_unique_for_overwrite<std::byte[]>(size);
    return std::make_shared<Storage>(std::move(bytes), size, weak_from_this());
  }

 private:
  void give(std::unique_ptr<std::byte[]> bytes, std::size_t size) {
    std::lock_guard lock(mutex_);
    if (size == size_ && count_ < spare_.size()) spare_[count_++] = std::move(bytes);
  }

  std::mutex mutex_;
  std::size_t size_ = 0, count_ = 0;
  std::array<std::unique_ptr<std::byte[]>, 8> spare_;
};

}  // namespace obsunix::media
