#include <chrono>

#include "obsunix/testing/mini_test.hpp"
#include "usage.hpp"

using namespace obsunix::app;
using std::chrono::milliseconds;
using std::chrono::seconds;

OBSUNIX_TEST(gpu_counters_count_each_drm_client_once) {
  const auto info = "pos:\t0\n"
                    "drm-driver:\ti915\n"
                    "drm-client-id:\t7\n"
                    "drm-pdev:\t0000:00:02.0\n"
                    "drm-engine-render:\t1000 ns\n"
                    "drm-engine-video:\t4000 ns\n"
                    "drm-engine-capacity-video:\t2\n";
  GpuCounters counters;
  add_fdinfo(info, counters);
  add_fdinfo(info, counters);  // a second descriptor of the same client
  add_fdinfo("pos:\t0\nflags:\t02\n", counters);
  REQUIRE(counters.size() == 2);
  const auto& video = counters.at("0000:00:02.0/7/video");
  CHECK_EQ(video.busy_ns, 4000u);
  CHECK_EQ(video.capacity, 2u);
}

OBSUNIX_TEST(usage_is_averaged_over_two_seconds) {
  UsageMeter meter(4);
  const auto reading = [](int second, std::uint64_t video) {
    UsageReading r;
    r.at = seconds(second);
    r.cpu = milliseconds(second * 1000);  // one processor of four
    r.video_bytes[0] = video;
    r.audio_bytes = static_cast<std::uint64_t>(second) * 16'000;
    // Two clients of one engine add up; the other engine is quieter.
    r.gpu["gpu/1/enc"] = {static_cast<std::uint64_t>(second) * 300'000'000, 1};
    r.gpu["gpu/2/enc"] = {static_cast<std::uint64_t>(second) * 200'000'000, 1};
    r.gpu["gpu/1/gfx"] = {static_cast<std::uint64_t>(second) * 100'000'000, 1};
    return r;
  };
  const auto first = meter.add(reading(0, 0));
  CHECK(!first.cpu_percent && !first.gpu_percent && !first.kbps[0]);
  meter.add(reading(1, 1'000'000));  // a keyframe lands in this second
  auto usage = meter.add(reading(2, 1'468'000));
  CHECK_EQ(*usage.cpu_percent, 25);
  CHECK_EQ(*usage.gpu_percent, 50);
  CHECK_EQ(*usage.kbps[0], 6000u);  // 734 kB/s of video and 16 kB/s of audio
  CHECK(!usage.kbps[1]);

  auto stopped = reading(3, 0);
  stopped.video_bytes[0].reset();
  stopped.gpu.clear();
  usage = meter.add(stopped);
  CHECK(!usage.kbps[0] && !usage.gpu_percent);
}

OBSUNIX_TEST(the_running_process_reports_its_cpu_time) {
  const auto before = read_process_usage();
  volatile unsigned sink = 0;
  while (read_process_usage().cpu - before.cpu < milliseconds(20)) {
    for (int i = 0; i < 100000; ++i) sink = sink + 1;
  }
  CHECK(read_process_usage().at > before.at);
}
