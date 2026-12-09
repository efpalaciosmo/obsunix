#pragma once

// A scriptable device backend: tests decide what exists, when a device opens,
// what it delivers, and when it disappears.

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <numbers>
#include <thread>
#include <vector>

#include "obsunix/devices/backend.hpp"

namespace obsunix::devices::testing {

inline bool wait_until(const std::function<bool()>& pred, int ms = 2000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

// A known test signal: `frames` stereo frames of a sine at `hz`, peak
// `amplitude`, starting at sample index `first`.
inline AudioBlock sine_block(std::uint32_t frames, float amplitude, float hz = 440.0f,
                             std::uint32_t first = 0, std::uint32_t rate = 48000) {
  auto samples = std::make_shared<std::vector<float>>(std::size_t{frames} * 2);
  for (std::uint32_t i = 0; i < frames; ++i) {
    const float v = amplitude * std::sin(2.0f * std::numbers::pi_v<float> * hz *
                                         static_cast<float>(first + i) / static_cast<float>(rate));
    (*samples)[i * 2] = (*samples)[i * 2 + 1] = v;
  }
  AudioBlock b;
  b.sample_rate = rate;
  b.layout = ChannelLayout::Stereo;
  b.frame_count = frames;
  b.samples = std::move(samples);
  return b;
}

inline VideoFrame solid_frame(std::uint32_t w, std::uint32_t h, std::chrono::milliseconds pts) {
  VideoFrame f;
  f.width = w;
  f.height = h;
  f.format = PixelFormat::Bgra8;
  f.pts = pts;
  f.planes[0] = {0, w * 4};
  f.storage = std::make_shared<MemoryFrameStorage>(std::vector<std::byte>(std::size_t{w} * h * 4));
  return f;
}

class FakeBackend;

// The stream the adapter holds. It only counts its own destruction; delivery is
// driven through the FakeBackend::Opening it belongs to.
class FakeStream final : public DeviceStream {
 public:
  explicit FakeStream(std::shared_ptr<std::atomic<int>> alive) : alive_(std::move(alive)) {
    alive_->fetch_add(1);
  }
  ~FakeStream() override { alive_->fetch_sub(1); }

 private:
  std::shared_ptr<std::atomic<int>> alive_;
};

class FakeBackend final : public DeviceBackend {
 public:
  struct Opening {
    std::string device_id;
    std::weak_ptr<DeviceListener> listener;
  };

  std::vector<DeviceInfo> list() override {
    std::lock_guard lock(mu_);
    return devices;
  }

  std::shared_ptr<DeviceStream> open(const std::string& device_id,
                                     std::weak_ptr<DeviceListener> listener) override {
    {
      std::lock_guard lock(mu_);
      openings_.push_back({device_id, listener});
    }
    if (auto_open) {
      if (auto l = listener.lock()) l->opened("Fake " + device_id);
    }
    return std::make_shared<FakeStream>(alive);
  }

  // ---- script ----

  Opening opening(std::size_t i) const {
    std::lock_guard lock(mu_);
    return openings_.at(i);
  }
  std::size_t opens() const {
    std::lock_guard lock(mu_);
    return openings_.size();
  }
  // The listener of opening `i`, or null once its session released it.
  std::shared_ptr<DeviceListener> listener(std::size_t i) const { return opening(i).listener.lock(); }

  bool auto_open = true;
  std::vector<DeviceInfo> devices;
  // Streams currently alive (created and not yet destroyed).
  std::shared_ptr<std::atomic<int>> alive = std::make_shared<std::atomic<int>>(0);

 private:
  mutable std::mutex mu_;
  std::vector<Opening> openings_;
};

}  // namespace obsunix::devices::testing
