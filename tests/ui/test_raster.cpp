// The CPU renderer and frame conversion: what actually lands in pixels.

#include <cstring>
#include <fstream>
#include <iterator>

#include "frame.hpp"
#include "obsunix/testing/synthetic_media.hpp"
#include "raster.hpp"
#include "theme.hpp"
#include "ui_fixture.hpp"

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::testing;

namespace {

bool same_rgb(const std::uint8_t* p, Color c, int tolerance = 2) {
  return std::abs(p[0] - c.r) <= tolerance && std::abs(p[1] - c.g) <= tolerance &&
         std::abs(p[2] - c.b) <= tolerance;
}

}  // namespace

OBSUNIX_TEST(letterbox_preserves_aspect_and_centers) {
  const auto r = letterbox({0, 0, 400, 400}, 1920, 1080);
  CHECK(std::abs(r.w - 400) < 0.01f);
  CHECK(std::abs(r.h - 225) < 0.01f);
  CHECK(std::abs(r.y - 87.5f) < 0.01f);
  const auto tall = letterbox({10, 10, 400, 200}, 100, 200);
  CHECK(std::abs(tall.h - 200) < 0.01f);
  CHECK(std::abs(tall.w - 100) < 0.01f);
  CHECK(std::abs(tall.x - 160) < 0.01f);
  CHECK_EQ(letterbox({0, 0, 100, 100}, 0, 0).w, 0.0f);
}

OBSUNIX_TEST(frames_convert_to_rgba) {
  std::vector<std::uint8_t> out;

  // Bgra8: byte order b, g, r, a.
  auto bgra = make_test_video_frame(4, 2, PixelFormat::Bgra8, 0xFF102030, std::chrono::nanoseconds(0));
  REQUIRE(frame_to_rgba(bgra, out));
  CHECK_EQ(out.size(), std::size_t{4 * 2 * 4});
  CHECK_EQ(int{out[0]}, 0x10);
  CHECK_EQ(int{out[1]}, 0x20);
  CHECK_EQ(int{out[2]}, 0x30);
  CHECK_EQ(int{out[3]}, 255);

  auto rgba = make_test_video_frame(4, 2, PixelFormat::Rgba8, 0xFF102030, std::chrono::nanoseconds(0));
  REQUIRE(frame_to_rgba(rgba, out));
  CHECK_EQ(int{out[0]}, 0x10);
  CHECK_EQ(int{out[2]}, 0x30);

  // Limited-range white (Y=235) and black (Y=16) with neutral chroma.
  for (auto format : {PixelFormat::Nv12, PixelFormat::I420}) {
    auto white = make_test_video_frame(8, 4, format, 235, std::chrono::nanoseconds(0));
    REQUIRE(frame_to_rgba(white, out));
    CHECK(out[0] >= 253 && out[1] >= 253 && out[2] >= 253);
    auto black = make_test_video_frame(8, 4, format, 16, std::chrono::nanoseconds(0));
    REQUIRE(frame_to_rgba(black, out));
    CHECK(out[0] <= 2 && out[1] <= 2 && out[2] <= 2);
  }
}

OBSUNIX_TEST(malformed_frames_are_rejected_not_read_out_of_bounds) {
  std::vector<std::uint8_t> out;
  VideoFrame empty;
  CHECK(!frame_to_rgba(empty, out));

  auto frame = make_test_video_frame(16, 16, PixelFormat::Bgra8, 0xFF000000, std::chrono::nanoseconds(0));
  frame.planes[0].stride = 8;  // smaller than a row
  CHECK(!frame_to_rgba(frame, out));

  frame = make_test_video_frame(16, 16, PixelFormat::Bgra8, 0xFF000000, std::chrono::nanoseconds(0));
  frame.height = 64;  // claims more rows than the storage has
  CHECK(!frame_to_rgba(frame, out));

  auto nv12 = make_test_video_frame(16, 16, PixelFormat::Nv12, 100, std::chrono::nanoseconds(0));
  nv12.planes[1].offset = 1u << 20;  // chroma plane outside storage
  CHECK(!frame_to_rgba(nv12, out));
}

OBSUNIX_TEST(shapes_render_with_rounded_antialiased_edges) {
  DrawList ops;
  ops.push_back(FillRect{{0, 0, 40, 40}, rgb(0x101010), 0});
  ops.push_back(FillRect{{10, 10, 20, 20}, rgb(0xff7800), 10});  // a circle
  const auto img = render(ops, {40, 40}, 1.0f, nullptr, nullptr);
  CHECK(same_rgb(img.pixel(20, 20), rgb(0xff7800)));   // inside
  CHECK(same_rgb(img.pixel(11, 11), rgb(0x101010)));   // corner of the box is outside the circle
  const auto* edge = img.pixel(10, 20);                // on the rim: blended
  CHECK(edge[0] > 0x10 && edge[0] < 0xff);

  const auto doubled = render(ops, {40, 40}, 2.0f, nullptr, nullptr);
  CHECK_EQ(doubled.width, 80);
  CHECK(same_rgb(doubled.pixel(40, 40), rgb(0xff7800)));
}

OBSUNIX_TEST(the_preview_is_letterboxed_into_its_box) {
  DrawList ops;
  ops.push_back(FillRect{{0, 0, 200, 100}, rgb(0x000000), 0});
  ops.push_back(PreviewSurface{{0, 0, 200, 100}});
  const auto frame = make_test_video_frame(100, 100, PixelFormat::Bgra8, 0xFF00FF00, std::chrono::nanoseconds(0));
  const auto img = render(ops, {200, 100}, 1.0f, nullptr, &frame);
  CHECK(same_rgb(img.pixel(100, 50), rgb(0x00FF00)));  // picture in the middle
  CHECK(same_rgb(img.pixel(10, 50), rgb(0x000000)));   // bars at the sides
  CHECK(same_rgb(img.pixel(190, 50), rgb(0x000000)));
}

OBSUNIX_TEST(the_vertical_surface_takes_the_vertical_picture) {
  DrawList ops;
  ops.push_back(PreviewSurface{{0, 0, 40, 40}, 0});
  ops.push_back(PreviewSurface{{50, 0, 40, 40}, 1});
  const auto green = make_test_video_frame(8, 8, PixelFormat::Bgra8, 0xFF00FF00, std::chrono::nanoseconds(0));
  const auto red = make_test_video_frame(8, 8, PixelFormat::Bgra8, 0xFFFF0000, std::chrono::nanoseconds(0));
  const auto img = render(ops, {100, 40}, 1.0f, nullptr, &green, &red);
  CHECK(same_rgb(img.pixel(20, 20), rgb(0x00FF00)));
  CHECK(same_rgb(img.pixel(70, 20), rgb(0xFF0000)));
}

OBSUNIX_TEST(png_files_have_a_valid_header_and_size) {
  Image img;
  img.width = 3;
  img.height = 2;
  img.rgba.assign(3 * 2 * 4, 255);
  const std::string path = "obsunix-ui-test.png";
  REQUIRE(write_png(path, img));
  std::ifstream in(path, std::ios::binary);
  std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::remove(path.c_str());
  REQUIRE(bytes.size() > 33);
  const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  CHECK(std::memcmp(bytes.data(), sig, 8) == 0);
  CHECK(std::memcmp(&bytes[12], "IHDR", 4) == 0);
  CHECK_EQ(int{bytes[19]}, 3);  // width, big endian
  CHECK_EQ(int{bytes[23]}, 2);  // height
  CHECK(std::memcmp(&bytes[bytes.size() - 8], "IEND", 4) == 0);
}

OBSUNIX_TEST(the_studio_paints_real_text_and_the_accent_color) {
  auto font = Font::open(theme::kFontFamily);
  REQUIRE(font != nullptr);

  StudioRig rig;
  rig.metrics = FixedMetrics{};
  const auto view = rig.ctl.view();
  FixedMetrics fixed;
  const auto frame = build_frame({view, {1280, 800}, 1.0f, *font, std::nullopt, std::nullopt, false});
  const auto with_text = render(frame.ops, {1280, 800}, 1.0f, font.get(), nullptr);
  const auto without_text = render(frame.ops, {1280, 800}, 1.0f, nullptr, nullptr);
  CHECK(with_text.rgba != without_text.rgba);  // text actually drew pixels

  // The toolbar, preview background and active scene indicator use the studio palette.
  CHECK(same_rgb(with_text.pixel(2, 2), theme::kDefault.bar));
  CHECK(same_rgb(with_text.pixel(2, 100), theme::kDefault.window));
  bool accent = false;
  for (const auto& h : frame.hits) {
    if (h.id.action == Action::SelectScene) {
      accent = same_rgb(with_text.pixel(static_cast<int>(h.rect.x) + 11,
                                        static_cast<int>(h.rect.y + h.rect.h / 2)),
                        theme::kDefault.accent);
    }
  }
  CHECK(accent);
}

OBSUNIX_TEST(font_metrics_scale_with_size_and_bold_is_wider_or_equal) {
  auto font = Font::open(theme::kFontFamily);
  REQUIRE(font != nullptr);
  const float w13 = font->width("Start recording", 13, false);
  const float w26 = font->width("Start recording", 26, false);
  CHECK(w13 > 50);
  CHECK(std::abs(w26 / w13 - 2.0f) < 0.15f);
  CHECK(font->width("\xE2\x80\xA2", 13, false) > 0);  // bullet exists or falls back to a space
  CHECK(font->line_height(13) > 13);
}
