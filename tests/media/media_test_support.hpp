#pragma once

// Helpers shared by the P3 tests.

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"

namespace obsunix::media::testing {

using Bgra = std::array<int, 4>;  // b, g, r, a

inline Bgra pixel(const VideoFrame& f, std::uint32_t x, std::uint32_t y) {
  const auto bytes = f.plane_bytes(0);
  const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data()) +
                  static_cast<std::size_t>(y) * f.planes[0].stride + std::size_t{x} * 4;
  return {p[0], p[1], p[2], p[3]};
}

inline bool near(int a, int b, int tolerance) { return a >= b - tolerance && a <= b + tolerance; }

// True when the pixel matches 0xRRGGBB within `tolerance` per channel.
inline bool is_color(const Bgra& px, std::uint32_t rgb, int tolerance = 2) {
  return near(px[2], (rgb >> 16) & 0xFF, tolerance) && near(px[1], (rgb >> 8) & 0xFF, tolerance) &&
         near(px[0], rgb & 0xFF, tolerance);
}

inline bool wait_until(const std::function<bool()>& pred,
                       std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!pred()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// Thread-safe collector. Optionally blocks inside on_packet until released, to
// model a sink that has stalled.
class CollectingSink final : public PacketSink {
 public:
  void on_packet(const EncodedPacket& packet) override {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return !blocked_; });
    packets_.push_back(packet);
  }

  void block() { std::lock_guard l(mutex_); blocked_ = true; }
  void release() {
    { std::lock_guard l(mutex_); blocked_ = false; }
    cv_.notify_all();
  }

  std::vector<EncodedPacket> packets() const {
    std::lock_guard l(mutex_);
    return packets_;
  }
  std::size_t size() const {
    std::lock_guard l(mutex_);
    return packets_.size();
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool blocked_ = false;
  std::vector<EncodedPacket> packets_;
};

}  // namespace obsunix::media::testing
