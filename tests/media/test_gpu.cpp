// The GPU paths against the software ones. Each test says so and passes when the
// machine running it has no GPU to test.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef OBSUNIX_TEST_HAVE_GBM
#include <fcntl.h>
#include <gbm.h>
#include <unistd.h>
#endif

#include "decode_support.hpp"
#include "engine_rig.hpp"
#include "media_test_support.hpp"
#include "obsunix/media/gpu_compositor.hpp"

using namespace obsunix;
using namespace obsunix::media;
using namespace obsunix::media::testing;

namespace {

// Noise, so a sample taken from the wrong place shows.
std::vector<std::byte> noise(std::size_t size, unsigned seed) {
  std::vector<std::byte> out(size);
  std::uint32_t x = seed * 2654435761u + 1;
  for (auto& b : out) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    b = static_cast<std::byte>(x >> 8);
  }
  return out;
}

// A frame of noise with some padding at the end of each row.
VideoFrame noisy(std::uint32_t w, std::uint32_t h, PixelFormat format, unsigned seed) {
  VideoFrame f;
  f.width = w;
  f.height = h;
  f.format = format;
  const std::uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
  std::size_t size = 0;
  if (format == PixelFormat::Nv12) {
    f.planes[0] = {0, w + 8};
    f.planes[1] = {std::size_t{w + 8} * h, cw * 2 + 8};
    size = f.planes[1].offset + std::size_t{cw * 2 + 8} * ch;
  } else if (format == PixelFormat::I420) {
    f.planes[0] = {0, w + 8};
    f.planes[1] = {std::size_t{w + 8} * h, cw + 4};
    f.planes[2] = {f.planes[1].offset + std::size_t{cw + 4} * ch, cw + 4};
    size = f.planes[2].offset + std::size_t{cw + 4} * ch;
  } else {
    f.planes[0] = {0, w * 4 + 16};
    size = std::size_t{w * 4 + 16} * h;
  }
  f.storage = std::make_shared<MemoryFrameStorage>(noise(size, seed));
  return f;
}

struct Difference {
  int worst = 0;
  std::size_t off = 0;  // pixels more than 2 levels apart
  std::size_t pixels = 0;
};

Difference compare(const VideoFrame& a, const VideoFrame& b) {
  Difference d;
  d.pixels = std::size_t{a.width} * a.height;
  const auto x = a.storage->bytes(), y = b.storage->bytes();
  if (x.size() != y.size()) return {255, d.pixels, d.pixels};
  for (std::size_t p = 0; p < d.pixels; ++p) {
    int worst = 0;
    for (std::size_t c = 0; c < 4; ++c) {
      worst = std::max(worst, std::abs(std::to_integer<int>(x[p * 4 + c]) -
                                       std::to_integer<int>(y[p * 4 + c])));
    }
    d.worst = std::max(d.worst, worst);
    d.off += worst > 2;
  }
  return d;
}

std::unique_ptr<GpuCompositor> open_gpu() {
  std::string why;
  auto gpu = GpuCompositor::create(&why);
  if (!gpu) std::printf("    skipped: %s\n", why.c_str());
  return gpu;
}

}  // namespace

OBSUNIX_TEST(gpu_compositor_draws_what_the_software_compositor_draws) {
  auto gpu = open_gpu();
  if (!gpu) return;
  std::printf("    %s\n", gpu->renderer().c_str());

  struct Case {
    const char* name;
    Size canvas, screen, camera;
    PixelFormat screen_format, camera_format;
  };
  const Case cases[] = {
      {"4K to 1080p, mjpg camera", {1920, 1080}, {3840, 2160}, {1280, 720}, PixelFormat::Bgra8, PixelFormat::Bgra8},
      {"4K to 720p, nv12 camera", {1280, 720}, {3840, 2160}, {1280, 720}, PixelFormat::Bgra8, PixelFormat::Nv12},
      {"1440p to 1080p, i420 camera", {1920, 1080}, {2560, 1440}, {640, 480}, PixelFormat::Rgba8, PixelFormat::I420},
      {"upscaled", {1920, 1080}, {1366, 768}, {320, 240}, PixelFormat::Bgra8, PixelFormat::Nv12},
      {"1:1, vertical", {1080, 1920}, {1920, 1080}, {1280, 720}, PixelFormat::Bgra8, PixelFormat::Bgra8},
  };
  for (const Case& c : cases) {
    const auto screen = noisy(c.screen.width, c.screen.height, c.screen_format, 1);
    const auto camera = noisy(c.camera.width, c.camera.height, c.camera_format, 2);
    auto scene = preset_canvas(Layout::ScreenWithCameraOverlay, CanvasId::Horizontal);
    auto plan = plan_canvas(c.canvas, scene, c.screen, c.camera);
    REQUIRE_EQ(plan.size(), std::size_t{2});
    plan[1].destination.x += static_cast<std::int32_t>(plan[1].destination.width) / 3;  // clipped

    // A half transparent overlay, premultiplied, partly off the canvas.
    std::vector<std::byte> pixels = noise(std::size_t{200} * 100 * 4, 3);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
      const int alpha = std::to_integer<int>(pixels[i + 3]);
      for (int n = 0; n < 3; ++n) {
        pixels[i + n] = static_cast<std::byte>(std::to_integer<int>(pixels[i + n]) * alpha / 255);
      }
    }
    plan.push_back({SourceSlot::Screen, {-40, 30, 200, 100},
                    std::make_shared<MemoryFrameStorage>(std::move(pixels))});

    const auto expected = Compositor(c.canvas.width, c.canvas.height)
                              .compose(plan, &screen, &camera, MediaTime{});
    const auto actual = gpu->compose(c.canvas, plan, &screen, &camera, MediaTime{});
    REQUIRE(actual.has_value());
    const auto d = compare(expected, *actual);
    std::printf("    %-28s worst %3d, %zu of %zu pixels off\n", c.name, d.worst, d.off, d.pixels);
    CHECK(d.worst <= 1);  // overlay blending rounds on its own
  }
}

#ifdef OBSUNIX_TEST_HAVE_GBM
namespace {

// A screen frame that exists only as a DMA-BUF: it has no bytes, so composing it
// succeeds only if the GPU reads the buffer itself.
class GbmStorage final : public FrameStorage {
 public:
  GbmStorage(DmaBuf buffer, std::size_t size) : buffer_(buffer), size_(size) {}
  ~GbmStorage() override { ::close(buffer_.fd); }
  std::span<const std::byte> bytes() const noexcept override { return {}; }
  std::size_t size() const noexcept override { return size_; }
  std::optional<DmaBuf> dmabuf() const noexcept override { return buffer_; }

 private:
  DmaBuf buffer_;
  std::size_t size_;
};

}  // namespace

OBSUNIX_TEST(gpu_compositor_reads_a_screen_frame_in_a_dmabuf_without_copying_it) {
  auto gpu = open_gpu();
  if (!gpu) return;
  const int device = ::open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
  gbm_device* gbm = device >= 0 ? gbm_create_device(device) : nullptr;
  gbm_bo* bo = gbm ? gbm_bo_create(gbm, 1920, 1080, GBM_FORMAT_XRGB8888,
                                   GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING)
                   : nullptr;
  if (!bo || !gpu->imports_dmabuf()) {
    std::printf("    skipped: no linear buffers to import here\n");
  } else {
    const auto pixels = noise(std::size_t{1920} * 1080 * 4, 5);
    std::uint32_t stride = 0;
    void* map_data = nullptr;
    auto* mapped = static_cast<std::byte*>(
        gbm_bo_map(bo, 0, 0, 1920, 1080, GBM_BO_TRANSFER_WRITE, &stride, &map_data));
    REQUIRE(mapped != nullptr);
    for (std::size_t y = 0; y < 1080; ++y) std::memcpy(mapped + y * stride, &pixels[y * 1920 * 4], 1920 * 4);
    gbm_bo_unmap(bo, map_data);

    VideoFrame direct;
    direct.width = 1920;
    direct.height = 1080;
    direct.planes[0] = {0, gbm_bo_get_stride(bo)};
    direct.storage = std::make_shared<GbmStorage>(
        DmaBuf{gbm_bo_get_fd(bo), 0, gbm_bo_get_stride(bo), 0},
        std::size_t{gbm_bo_get_stride(bo)} * 1080);
    VideoFrame copied = direct;
    copied.planes[0] = {0, 1920 * 4};
    copied.storage = std::make_shared<MemoryFrameStorage>(pixels);

    const auto plan = plan_canvas({1280, 720}, preset_canvas(Layout::ScreenOnly, CanvasId::Horizontal),
                                  Size{1920, 1080}, std::nullopt);
    const auto expected = Compositor(1280, 720).compose(plan, &copied, nullptr, MediaTime{});
    const auto actual = gpu->compose({1280, 720}, plan, &direct, nullptr, MediaTime{});
    REQUIRE(actual.has_value());
    const auto d = compare(expected, *actual);
    std::printf("    worst %d, %zu pixels off\n", d.worst, d.off);
    CHECK(d.worst == 0);
    CHECK(gpu->imports_dmabuf());
  }
  if (bo) gbm_bo_destroy(bo);
  if (gbm) gbm_device_destroy(gbm);
  if (device >= 0) ::close(device);
}
#endif

namespace {

// Two seconds of a red picture through an engine allowed to use the GPU.
void encode_red(Rig& rig, CollectingSink& sink) {
  rig.engine->attach(OutputKind::Recording, sink);
  rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, kRed));
  // In real time, near enough: an encoder reports a refusal on its own thread.
  rig.run(std::chrono::seconds(2), [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
  rig.engine->stop();
}

}  // namespace

OBSUNIX_TEST(gpu_engine_encodes_a_stream_with_the_right_colours) {
  MediaConfig cfg = test_config();
  cfg.width = 640;
  cfg.height = 360;
  cfg.use_gpu = true;
  Rig rig(cfg);
  CollectingSink sink;
  encode_red(rig, sink);
  const auto stats = rig.engine->stats();
  std::printf("    direct GPU frames: %llu\n", (unsigned long long)stats.canvases[0].direct_frames);
  CHECK(stats.canvases[0].video_bytes > 0 && stats.audio_bytes > 0);
  std::printf("    encoder %s, composition %s\n", rig.engine->encoder_summary()->c_str(),
              rig.engine->compositor_summary().c_str());
  const auto frames = decode_video(sink.packets());
  REQUIRE(frames.size() >= 40);
  const auto* p = &frames[20].bgra[(std::size_t{180} * 640 + 320) * 4];
  CHECK(is_color(Bgra{p[0], p[1], p[2], p[3]}, kRed, 24));
}

// Above 30 fps only every other frame is read back for the preview, so a GPU
// encoder alternates between its own surfaces and memory. A surface reused too
// early, or a stale picture, would show the wrong colour.
OBSUNIX_TEST(gpu_engine_keeps_a_changing_picture_in_order_at_60_fps) {
  MediaConfig cfg = test_config();
  cfg.width = 640;
  cfg.height = 360;
  cfg.fps = 60;
  cfg.use_gpu = true;
  Rig rig(cfg);
  CollectingSink sink;
  rig.engine->attach(OutputKind::Recording, sink);
  constexpr std::array colours{kRed, kGreen, kBlue};
  constexpr int kSegments = 12, kFrames = 12;  // 200 ms each
  for (int n = 0; n < kSegments; ++n) {
    std::optional<VideoFrame> shown;
    rig.run(std::chrono::milliseconds(200), [&] {
      // New memory every time, so every tick draws into another surface.
      rig.engine->on_video_frame(SourceSlot::Screen, kScreenSession, solid(640, 360, colours[n % 3]));
      if (auto frame = rig.preview.take()) shown = std::move(frame);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    });
    REQUIRE(shown.has_value());
    CHECK(is_color(pixel(*shown, 320, 180), colours[n % 3], 4));
  }
  rig.engine->stop();
  const auto stats = rig.engine->stats().canvases[0];
  std::printf("    direct GPU frames: %llu, composed %llu\n", (unsigned long long)stats.direct_frames,
              (unsigned long long)stats.compositions);
  CHECK(stats.compositions >= (kSegments - 1) * kFrames);
  const auto frames = decode_video(sink.packets());
  REQUIRE(frames.size() >= (kSegments - 1) * kFrames);
  for (std::size_t n = kFrames / 2; n < frames.size(); n += kFrames) {
    const auto* p = &frames[n].bgra[(std::size_t{180} * 640 + 320) * 4];
    CHECK(is_color(Bgra{p[0], p[1], p[2], p[3]}, colours[(n / kFrames) % 3], 24));
  }
}

OBSUNIX_TEST(gpu_engine_uses_software_for_a_size_gpu_encoders_are_not_given) {
  MediaConfig cfg = test_config();
  cfg.width = 160;  // refused before any GPU encoder sees it
  cfg.height = 90;
  cfg.use_gpu = true;
  Rig rig(cfg);
  std::atomic<int> faults{0};
  rig.engine->set_fault_handler([&](const Reason&, auto) { ++faults; });
  CollectingSink sink;
  encode_red(rig, sink);
  CHECK(rig.engine->encoder_summary()->find("(software)") != std::string::npos);
  CHECK_EQ(faults.load(), 0);
  CHECK(decode_video(sink.packets()).size() >= 40);
}

// The picture sizes the studio offers, including 854 wide, which is not a
// multiple of 16.
OBSUNIX_TEST(gpu_engine_encodes_every_studio_size_at_its_own_size) {
  for (const auto& size : {Size{854, 480}, Size{1280, 720}, Size{1920, 1080}}) {
    MediaConfig cfg = test_config();
    cfg.width = size.width;
    cfg.height = size.height;
    cfg.use_gpu = true;
    Rig rig(cfg);
    CollectingSink sink;
    encode_red(rig, sink);
    const auto frames = decode_video(sink.packets());
    REQUIRE(!frames.empty());
    CHECK_EQ(frames.back().width, size.width);
    CHECK_EQ(frames.back().height, size.height);
    const auto* p = &frames.back().bgra[(std::size_t{size.height / 2} * size.width + size.width / 2) * 4];
    CHECK(is_color(Bgra{p[0], p[1], p[2], p[3]}, kRed, 24));
  }
}
