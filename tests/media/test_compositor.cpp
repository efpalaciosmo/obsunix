#include <limits>

#include "media_test_support.hpp"
#include "obsunix/media/compositor.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "obsunix/testing/synthetic_media.hpp"

using namespace obsunix;
using namespace obsunix::media;
using namespace obsunix::media::testing;
using obsunix::testing::make_test_video_frame;

namespace {
constexpr std::uint32_t kRed = 0xFF0000, kGreen = 0x00FF00, kBlue = 0x0000FF;
constexpr Size kCanvas{320, 180};

VideoFrame solid(std::uint32_t w, std::uint32_t h, std::uint32_t rgb, PixelFormat f = PixelFormat::Bgra8) {
  return make_test_video_frame(w, h, f, 0xFF000000u | rgb, MediaTime{});
}

CanvasScene preset(Layout layout) { return preset_canvas(layout, CanvasId::Horizontal); }
}  // namespace

OBSUNIX_TEST(plan_fits_each_source_inside_its_layer_box) {
  // Full boxes: letterboxed to the source aspect, hidden camera left out.
  const auto screen_only = plan_canvas(kCanvas, preset(Layout::ScreenOnly), Size{640, 480}, Size{640, 360});
  REQUIRE_EQ(screen_only.size(), std::size_t{1});
  CHECK(screen_only[0].slot == SourceSlot::Screen);
  CHECK(screen_only[0].destination == (Rect{40, 0, 240, 180}));

  CanvasScene scene = preset(Layout::ScreenWithCameraOverlay);
  scene.layer(SourceSlot::Camera).rect = {0.5f, 0.25f, 0.5f, 0.25f};  // 160x45 at (160, 45)
  const auto plan = plan_canvas(kCanvas, scene, Size{1920, 1080}, Size{640, 480});
  REQUIRE_EQ(plan.size(), std::size_t{2});
  CHECK(plan[0].destination == (Rect{0, 0, 320, 180}));
  CHECK(plan[1].slot == SourceSlot::Camera);
  CHECK(plan[1].destination == (Rect{210, 45, 60, 45}));  // 4:3 centered in the box

  // A 16:9 screen on the vertical canvas keeps its aspect.
  const auto vertical = plan_canvas(Size{180, 320}, preset(Layout::ScreenOnly), Size{1920, 1080}, std::nullopt);
  REQUIRE_EQ(vertical.size(), std::size_t{1});
  CHECK(vertical[0].destination == (Rect{0, 109, 180, 101}));
}

OBSUNIX_TEST(plan_follows_the_layer_order_and_has_no_fallback) {
  CanvasScene scene = preset(Layout::ScreenWithCameraOverlay);
  std::swap(scene.layers[0], scene.layers[1]);  // screen on top
  const auto plan = plan_canvas(kCanvas, scene, Size{1920, 1080}, Size{640, 360});
  REQUIRE_EQ(plan.size(), std::size_t{2});
  CHECK(plan[0].slot == SourceSlot::Camera);
  CHECK(plan[1].slot == SourceSlot::Screen);

  // Without a screen the camera stays in its inset; it does not fill the canvas.
  const auto inset = plan_canvas(kCanvas, preset(Layout::ScreenWithCameraOverlay), std::nullopt, Size{640, 360});
  REQUIRE_EQ(inset.size(), std::size_t{1});
  CHECK(inset[0].destination == (Rect{234, 129, 80, 45}));
  // Hidden layers and absent sources draw nothing.
  CHECK(plan_canvas(kCanvas, preset(Layout::CameraOnly), Size{1920, 1080}, std::nullopt).empty());
  CHECK(plan_canvas(kCanvas, preset(Layout::ScreenOnly), std::nullopt, Size{640, 360}).empty());
}

OBSUNIX_TEST(plan_keeps_boxes_that_leave_the_canvas_and_skips_pictures_that_miss_it) {
  CanvasScene scene = preset(Layout::ScreenOnly);
  // The screen cropped to fill the vertical canvas: wider than it, centered.
  scene.layer(SourceSlot::Screen).rect = {-1.0f, 0.0f, 3.0f, 1.0f};
  auto plan = plan_canvas(Size{180, 320}, scene, Size{1920, 1080}, std::nullopt);
  REQUIRE_EQ(plan.size(), std::size_t{1});
  CHECK(plan[0].destination == (Rect{-180, 8, 540, 304}));
  // The box overlaps the canvas, but the picture centered in it does not.
  scene.layer(SourceSlot::Screen).rect = {-0.9f, 0.0f, 1.0f, 1.0f};
  CHECK(plan_canvas(kCanvas, scene, Size{100, 1000}, std::nullopt).empty());
  // A box that is not usable draws nothing.
  scene.layer(SourceSlot::Screen).rect = {0.0f, 0.0f, std::numeric_limits<float>::quiet_NaN(), 1.0f};
  CHECK(plan_canvas(kCanvas, scene, Size{1920, 1080}, std::nullopt).empty());
}

OBSUNIX_TEST(compose_clips_a_layer_to_the_canvas_and_keeps_the_picture_where_it_belongs) {
  // Left half red, right half blue; the same for every format path that clips.
  std::vector<std::byte> bytes(320 * 180 * 4, std::byte{0});
  for (std::size_t y = 0; y < 180; ++y)
    for (std::size_t x = 0; x < 320; ++x) bytes[(y * 320 + x) * 4 + (x < 160 ? 2 : 0)] = std::byte{255};
  VideoFrame halves;
  halves.width = 320;
  halves.height = 180;
  halves.planes[0] = {0, 320 * 4};
  halves.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
  const Compositor c(320, 180);

  CanvasScene scene = preset(Layout::ScreenOnly);
  for (const float size : {1.0f, 2.0f}) {  // 1:1 copy and scaled paths
    // Centered on the canvas's left edge: only the right half is visible.
    scene.layer(SourceSlot::Screen).rect = {-size / 2, 0.0f, size, size};
    auto out = c.compose(scene, &halves, nullptr, MediaTime{});
    CHECK(is_color(pixel(out, 4, 0), kBlue));  // a few pixels past the color seam
    CHECK(is_color(pixel(out, 150, 90), kBlue));
    // Centered on the right edge: only the left half.
    scene.layer(SourceSlot::Screen).rect = {1.0f - size / 2, 0.0f, size, size};
    out = c.compose(scene, &halves, nullptr, MediaTime{});
    CHECK(is_color(pixel(out, 315, 90), kRed));
    CHECK(is_color(pixel(out, 170, 90), kRed));
  }
  // The largest box the core accepts, far off to one corner.
  scene.layer(SourceSlot::Screen).rect = {-3.9f, -3.9f, 4.0f, 4.0f};
  const auto out = c.compose(scene, &halves, nullptr, MediaTime{});
  CHECK(is_color(pixel(out, 4, 0), kBlue));
  CHECK(is_color(pixel(out, 40, 20), 0x000000));
}

OBSUNIX_TEST(compose_screen_only_fills_the_canvas_and_letterboxes_other_aspects) {
  Compositor c(320, 180);
  const auto screen = solid(640, 480, kRed);
  const auto camera = solid(640, 360, kGreen);
  const VideoFrame out = c.compose(preset(Layout::ScreenOnly), &screen, &camera, std::chrono::seconds(7));
  CHECK_EQ(out.width, 320u);
  CHECK_EQ(out.height, 180u);
  CHECK(out.format == PixelFormat::Bgra8);
  CHECK(out.pts == std::chrono::seconds(7));
  CHECK(is_color(pixel(out, 160, 90), kRed));
  CHECK(is_color(pixel(out, 10, 90), 0x000000));    // pillarbox
  CHECK(is_color(pixel(out, 310, 90), 0x000000));
  CHECK_EQ(pixel(out, 160, 90)[3], 255);
}

OBSUNIX_TEST(compose_camera_only_ignores_the_screen) {
  Compositor c(320, 180);
  const auto screen = solid(1920, 1080, kRed);
  const auto camera = solid(640, 360, kGreen);
  const VideoFrame out = c.compose(preset(Layout::CameraOnly), &screen, &camera, MediaTime{});
  CHECK(is_color(pixel(out, 5, 5), kGreen));
  CHECK(is_color(pixel(out, 315, 175), kGreen));
  CHECK(is_color(pixel(out, 160, 90), kGreen));
}

OBSUNIX_TEST(compose_overlay_shows_the_camera_over_the_screen) {
  Compositor c(320, 180);
  const auto screen = solid(1920, 1080, kRed);
  const auto camera = solid(640, 480, kBlue);
  const VideoFrame out = c.compose(preset(Layout::ScreenWithCameraOverlay), &screen, &camera, MediaTime{});
  const Rect r = plan_canvas(kCanvas, preset(Layout::ScreenWithCameraOverlay), Size{1920, 1080},
                             Size{640, 480})[1].destination;
  CHECK(is_color(pixel(out, r.x + r.width / 2, r.y + r.height / 2), kBlue));
  CHECK(is_color(pixel(out, r.x, r.y), kBlue));
  CHECK(is_color(pixel(out, r.x - 2, r.y - 2), kRed));
  CHECK(is_color(pixel(out, 5, 5), kRed));
  CHECK(is_color(pixel(out, 160, 90), kRed));
}

OBSUNIX_TEST(compose_without_available_video_is_a_black_frame) {
  Compositor c(320, 180);
  const VideoFrame out = c.compose(preset(Layout::ScreenWithCameraOverlay), nullptr, nullptr, MediaTime{});
  CHECK(is_color(pixel(out, 0, 0), 0x000000, 0));
  CHECK(is_color(pixel(out, 319, 179), 0x000000, 0));
  CHECK_EQ(pixel(out, 100, 100)[3], 255);
}

OBSUNIX_TEST(reused_canvas_memory_keeps_readers_intact_and_clears_uncovered_pixels) {
  VideoFrame held;
  {
    Compositor c(16, 16);
    const auto scene = preset(Layout::ScreenOnly);
    const auto red = solid(16, 16, kRed);
    const auto green = solid(16, 8, kGreen);
    held = c.compose(scene, &red, nullptr, {});
    // Release a filled frame, then draw a letterboxed picture and an empty one.
    c.compose(scene, &red, nullptr, {});
    const auto wide = c.compose(scene, &green, nullptr, {});
    CHECK(pixel(wide, 0, 0) == (Bgra{0, 0, 0, 255}));
    CHECK(pixel(wide, 8, 8) == (Bgra{0, 255, 0, 255}));
    c.compose(scene, &red, nullptr, {});
    const auto blank = c.compose(scene, nullptr, nullptr, {});
    CHECK(pixel(blank, 8, 8) == (Bgra{0, 0, 0, 255}));
    CHECK(pixel(wide, 8, 8) == (Bgra{0, 255, 0, 255}));
  }
  CHECK(pixel(held, 8, 8) == (Bgra{0, 0, 255, 255}));
}

OBSUNIX_TEST(compose_converts_every_supported_pixel_format) {
  Compositor c(64, 36);
  // Rgba8: 0xAARRGGBB stored in RGBA byte order.
  const auto rgba = make_test_video_frame(64, 36, PixelFormat::Rgba8, 0x80CC6633, MediaTime{});
  CHECK(is_color(pixel(c.compose(preset(Layout::ScreenOnly), &rgba, nullptr, MediaTime{}), 32, 18), 0xCC6633, 0));
  // Planar and semi-planar fixtures use luma = low byte, neutral chroma (BT.709 limited range).
  for (PixelFormat f : {PixelFormat::Nv12, PixelFormat::I420}) {
    const auto gray = make_test_video_frame(64, 36, f, 0xFF000080, MediaTime{});
    const auto px = pixel(c.compose(preset(Layout::ScreenOnly), &gray, nullptr, MediaTime{}), 32, 18);
    CHECK(is_color(px, 0x828282, 2));  // (128 - 16) * 1.164
    const auto white = make_test_video_frame(64, 36, f, 0xFF0000EB, MediaTime{});
    CHECK(is_color(pixel(c.compose(preset(Layout::ScreenOnly), &white, nullptr, MediaTime{}), 32, 18), 0xFFFFFF, 1));
  }
}

OBSUNIX_TEST(compose_scaling_preserves_solid_colors_and_averages_detail) {
  Compositor c(320, 180);
  const auto big = solid(1920, 1080, 0x336699);
  CHECK(is_color(pixel(c.compose(preset(Layout::ScreenOnly), &big, nullptr, MediaTime{}), 100, 100), 0x336699, 0));

  // One-pixel black/white columns: half-size downscaling lands near mid gray.
  std::vector<std::byte> bytes(640 * 360 * 4);
  for (std::size_t y = 0; y < 360; ++y)
    for (std::size_t x = 0; x < 640; ++x)
      for (std::size_t k = 0; k < 4; ++k)
        bytes[(y * 640 + x) * 4 + k] = std::byte{static_cast<unsigned char>(k == 3 ? 255 : (x % 2 ? 255 : 0))};
  VideoFrame stripes;
  stripes.width = 640; stripes.height = 360; stripes.format = PixelFormat::Bgra8;
  stripes.planes[0] = {0, 640 * 4};
  stripes.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
  const auto px = pixel(c.compose(preset(Layout::ScreenOnly), &stripes, nullptr, MediaTime{}), 100, 50);
  CHECK(near(px[1], 128, 3));
}

OBSUNIX_TEST(compose_three_tap_downscale_preserves_filter_weights_and_channel_order) {
  constexpr std::uint32_t stride = 28;
  constexpr std::uint32_t offset = 4;
  Compositor c(2, 2);
  for (const PixelFormat format : {PixelFormat::Bgra8, PixelFormat::Rgba8}) {
    std::vector<std::byte> bytes(offset + 6 * stride, std::byte{0xFF});
    for (unsigned y = 0; y < 6; ++y) {
      for (unsigned x = 0; x < 6; ++x) {
        auto* p = bytes.data() + offset + y * stride + x * 4;
        const auto red = std::byte{static_cast<unsigned char>(x / 3 * 24 + (x % 3 == 0 ? 192 : 0))};
        const auto green = std::byte{static_cast<unsigned char>(y / 3 * 48)};
        const auto blue = std::byte{static_cast<unsigned char>(x % 3 == 2 && y % 3 == 2 ? 255 : 0)};
        const bool bgra = format == PixelFormat::Bgra8;
        p[0] = bgra ? blue : red;
        p[1] = green;
        p[2] = bgra ? red : blue;
        p[3] = std::byte{0};
      }
    }
    VideoFrame source;
    source.width = 6;
    source.height = 6;
    source.format = format;
    source.planes[0] = {offset, stride};
    source.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
    const auto out = c.compose(preset(Layout::ScreenOnly), &source, nullptr, MediaTime{});
    // The first tap gets weight 86 and the others 85 (sum: 256).
    CHECK(pixel(out, 0, 0) == (Bgra{28, 0, 65, 255}));
    CHECK(pixel(out, 1, 0) == (Bgra{28, 0, 89, 255}));
    CHECK(pixel(out, 0, 1) == (Bgra{28, 48, 65, 255}));
    CHECK(pixel(out, 1, 1) == (Bgra{28, 48, 89, 255}));
  }
}

OBSUNIX_TEST(compose_upscaling_is_smooth_not_blocky) {
  Compositor c(320, 180);
  // 2x1 gradient frame (black, white) stretched over the canvas.
  std::vector<std::byte> bytes = {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255},
                                  std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
  VideoFrame tiny;
  tiny.width = 2; tiny.height = 1; tiny.format = PixelFormat::Bgra8;
  tiny.planes[0] = {0, 8};
  tiny.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));
  const VideoFrame out = c.compose(preset(Layout::ScreenOnly), &tiny, nullptr, MediaTime{});
  // Fit: 2x1 into 320x180 is 320x160, centered vertically.
  const int left = pixel(out, 5, 90)[1], mid = pixel(out, 160, 90)[1], right = pixel(out, 314, 90)[1];
  CHECK(left < mid && mid < right);
  CHECK(near(mid, 128, 10));
}

OBSUNIX_TEST(compose_ignores_frames_whose_planes_do_not_fit_their_storage) {
  Compositor c(64, 36);
  VideoFrame bad = solid(64, 36, kRed);
  bad.planes[0].stride = 64 * 8;  // rows would run past the end of the storage
  CHECK(!is_valid_frame(bad));
  const VideoFrame out = c.compose(preset(Layout::ScreenOnly), &bad, nullptr, MediaTime{});
  CHECK(is_color(pixel(out, 32, 18), 0x000000, 0));
  VideoFrame empty;
  CHECK(!is_valid_frame(empty));
}

OBSUNIX_TEST(an_overlay_is_blended_above_the_sources_and_clipped_to_the_canvas) {
  // 40x20 pixels of white at half opacity, premultiplied.
  std::vector<std::byte> bytes(40 * 20 * 4, std::byte{128});
  VideoFrame picture;
  picture.width = 40;
  picture.height = 20;
  picture.planes[0] = {0, 160};
  picture.storage = std::make_shared<const MemoryFrameStorage>(std::move(bytes));

  const VideoFrame screen = solid(320, 180, kRed);
  auto plan = plan_canvas(kCanvas, preset(Layout::ScreenOnly), Size{320, 180}, std::nullopt);
  place_overlay(plan, kCanvas, {0.25f, 0.5f, 0.5f, 0.25f}, picture);  // box 160x45 at (80, 90)
  place_overlay(plan, kCanvas, {-0.0625f, 0.0f, 0.125f, 0.125f}, picture);  // half off the left
  REQUIRE_EQ(plan.size(), std::size_t{3});
  CHECK(plan[1].destination == (Rect{140, 102, 40, 20}));

  const auto out = Compositor(320, 180).compose(plan, &screen, nullptr, MediaTime{});
  CHECK(is_color(pixel(out, 150, 110), 0xFF8080));
  CHECK(is_color(pixel(out, 139, 110), kRed));
  CHECK(is_color(pixel(out, 5, 12), 0xFF8080));
  CHECK_EQ(pixel(out, 150, 110)[3], 255);
}
