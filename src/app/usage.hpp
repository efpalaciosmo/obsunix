#pragma once

// What the studio's status bar says about the cost of running: this process's
// CPU and GPU time, and the bytes its encoders really produced.

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "model.hpp"

namespace obsunix::app {

struct GpuEngine {
  std::uint64_t busy_ns = 0;
  std::uint32_t capacity = 1;  // identical units behind one counter
};
// By device, DRM client and engine name.
using GpuCounters = std::map<std::string, GpuEngine>;

// Adds the engine counters of one /proc/<pid>/fdinfo entry. Descriptors of the
// same DRM client repeat them, and are counted once.
void add_fdinfo(std::string_view text, GpuCounters& counters);

// Totals since some fixed point, taken at `at`.
struct UsageReading {
  std::chrono::nanoseconds at{};
  std::chrono::nanoseconds cpu{};
  GpuCounters gpu;
  std::array<std::optional<std::uint64_t>, 2> video_bytes;  // set while that canvas is encoded
  std::uint64_t audio_bytes = 0;
};

// The process's CPU time and GPU counters now; no encoded bytes.
UsageReading read_process_usage();

// Turns readings taken about once a second into rates over the last two, one
// keyframe interval, so a keyframe does not make the bitrate jump.
class UsageMeter {
 public:
  explicit UsageMeter(unsigned processors) : processors_(processors ? processors : 1) {}
  ui::UsageStats add(UsageReading reading);

 private:
  unsigned processors_;
  std::deque<UsageReading> readings_;
};

}  // namespace obsunix::app
