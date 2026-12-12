#include "usage.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace obsunix::app {
namespace {

std::uint64_t number(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
  std::uint64_t value = 0;
  std::from_chars(text.data(), text.data() + text.size(), value);  // " ns" is left over
  return value;
}

}  // namespace

void add_fdinfo(std::string_view text, GpuCounters& counters) {
  std::string_view device, client;
  std::vector<std::pair<std::string_view, std::uint64_t>> busy, capacity;
  while (!text.empty()) {
    const auto end = text.find('\n');
    const auto line = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    auto key = line.substr(0, colon);
    auto value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    if (key == "drm-pdev") {
      device = value;
    } else if (key == "drm-client-id") {
      client = value;
    } else if (key.starts_with("drm-engine-capacity-")) {
      capacity.emplace_back(key.substr(20), number(value));
    } else if (key.starts_with("drm-engine-")) {
      busy.emplace_back(key.substr(11), number(value));
    }
  }
  if (client.empty()) return;
  for (const auto& [engine, ns] : busy) {
    auto& out = counters[std::string(device) + '/' + std::string(client) + '/' + std::string(engine)];
    out.busy_ns = std::max(out.busy_ns, ns);
    for (const auto& [name, units] : capacity) {
      if (name == engine && units > 0) out.capacity = static_cast<std::uint32_t>(units);
    }
  }
}

UsageReading read_process_usage() {
  UsageReading r;
  r.at = std::chrono::steady_clock::now().time_since_epoch();
  rusage self{};
  if (::getrusage(RUSAGE_SELF, &self) == 0) {
    for (const timeval& t : {self.ru_utime, self.ru_stime}) {
      r.cpu += std::chrono::seconds(t.tv_sec) + std::chrono::microseconds(t.tv_usec);
    }
  }
  std::error_code ec;
  for (std::filesystem::directory_iterator it("/proc/self/fd", ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code gone;  // a descriptor may close while we look
    const auto target = std::filesystem::read_symlink(it->path(), gone);
    if (gone || !target.native().starts_with("/dev/dri/")) continue;
    std::ifstream file(std::filesystem::path("/proc/self/fdinfo") / it->path().filename());
    std::ostringstream text;
    text << file.rdbuf();
    add_fdinfo(text.str(), r.gpu);
  }
  return r;
}

ui::UsageStats UsageMeter::add(UsageReading reading) {
  readings_.push_back(std::move(reading));
  if (readings_.size() > 3) readings_.pop_front();
  const UsageReading& then = readings_.front();
  const UsageReading& now = readings_.back();
  ui::UsageStats out;
  const double elapsed = static_cast<double>((now.at - then.at).count());
  if (elapsed <= 0) return out;

  const double cpu = static_cast<double>((now.cpu - then.cpu).count()) / elapsed / processors_;
  out.cpu_percent = static_cast<int>(std::lround(std::clamp(cpu, 0.0, 1.0) * 100));

  if (!now.gpu.empty()) {
    // The busiest kind of engine: several clients of one engine add up.
    std::map<std::string_view, double> load;
    for (const auto& [key, engine] : now.gpu) {
      // A client that appeared since `then` has done all its work since.
      const auto old = then.gpu.find(key);
      const std::uint64_t before = old == then.gpu.end() ? 0 : old->second.busy_ns;
      if (engine.busy_ns < before) continue;
      const std::string_view name(key);
      const auto engine_name = name.substr(name.rfind('/') + 1);
      load[engine_name] += static_cast<double>(engine.busy_ns - before) / elapsed / engine.capacity;
    }
    double busiest = 0;
    for (const auto& [name, value] : load) busiest = std::max(busiest, value);
    out.gpu_percent = static_cast<int>(std::lround(std::min(busiest, 1.0) * 100));
  }

  for (std::size_t c = 0; c < 2; ++c) {
    if (!now.video_bytes[c] || !then.video_bytes[c]) continue;
    const auto bytes = *now.video_bytes[c] - *then.video_bytes[c] + (now.audio_bytes - then.audio_bytes);
    // Bits per nanosecond, scaled to kilobits per second.
    out.kbps[c] = static_cast<std::uint32_t>(std::llround(static_cast<double>(bytes) * 8e6 / elapsed));
  }
  return out;
}

}  // namespace obsunix::app
