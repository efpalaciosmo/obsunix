// The real overlay rasterizer: text with Pango, images through cairo.

#include <cairo.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "media_test_support.hpp"
#include "obsunix/media/overlay_raster.hpp"
#include "obsunix/testing/mini_test.hpp"

using namespace obsunix;
using namespace obsunix::media;
using namespace obsunix::media::testing;

namespace {

Overlay text(std::string content, TextColor color = TextColor::White, bool backdrop = true) {
  Overlay o;
  o.content = std::move(content);
  o.color = color;
  o.backdrop = backdrop;
  return o;
}

// How many pixels have any coverage, and how many are fully transparent.
std::pair<std::size_t, std::size_t> coverage(const VideoFrame& f) {
  std::size_t covered = 0, clear = 0;
  for (std::uint32_t y = 0; y < f.height; ++y) {
    for (std::uint32_t x = 0; x < f.width; ++x) {
      (pixel(f, x, y)[3] == 0 ? clear : covered) += 1;
    }
  }
  return {covered, clear};
}

}  // namespace

OBSUNIX_TEST(text_fills_the_height_of_its_box_and_never_leaves_it) {
  const auto rasterizer = make_overlay_rasterizer();
  const auto word = rasterizer->render(text("Hola"), {800, 100});
  REQUIRE(word.has_value());
  CHECK(is_valid_frame(*word));
  CHECK(word->height >= 60 && word->height <= 100);
  CHECK(word->width < 400);
  // A long line shrinks until it fits the width.
  const auto line = rasterizer->render(
      text("A much longer announcement that cannot fit at the full height of the box"), {400, 100});
  REQUIRE(line.has_value());
  CHECK(line->width <= 400);
  CHECK(line->height < 40);
}

OBSUNIX_TEST(text_has_glyphs_and_the_backdrop_is_optional) {
  const auto rasterizer = make_overlay_rasterizer();
  const auto bare = rasterizer->render(text("Hi", TextColor::Orange, false), {300, 80});
  const auto plated = rasterizer->render(text("Hi", TextColor::Orange, true), {300, 80});
  REQUIRE(bare.has_value() && plated.has_value());
  const auto [ink, clear] = coverage(*bare);
  CHECK(ink > 50);
  CHECK(clear > ink);  // mostly background
  CHECK(coverage(*plated).first > coverage(*plated).second);
}

OBSUNIX_TEST(images_keep_their_aspect_and_come_premultiplied) {
  auto name = (std::filesystem::temp_directory_path() / "obsunix-overlay-XXXXXX").string();
  REQUIRE(::mkdtemp(name.data()) != nullptr);
  const std::filesystem::path folder = name;
  const auto file = folder / "half red.png";
  cairo_surface_t* source = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 40, 20);
  cairo_t* cr = cairo_create(source);
  cairo_set_source_rgba(cr, 1, 0, 0, 0.5);  // red at half opacity
  cairo_paint(cr);
  cairo_destroy(cr);
  REQUIRE(cairo_surface_write_to_png(source, file.c_str()) == CAIRO_STATUS_SUCCESS);
  cairo_surface_destroy(source);

  Overlay o;
  o.kind = OverlayKind::Image;
  o.content = file.string();
  const auto rasterizer = make_overlay_rasterizer();
  const auto picture = rasterizer->render(o, {100, 100});
  REQUIRE(picture.has_value());
  CHECK_EQ(picture->width, 100u);
  CHECK_EQ(picture->height, 50u);
  const auto px = pixel(*picture, 50, 25);
  CHECK(near(px[2], 128, 2));
  CHECK(near(px[3], 128, 2));
  CHECK_EQ(px[0], 0);

  std::ofstream(folder / "not an image.png") << "this is not a picture at all, just text";
  o.content = (folder / "not an image.png").string();
  CHECK(!rasterizer->render(o, {100, 100}).has_value());
  o.content = (folder / "missing.png").string();
  CHECK(!rasterizer->render(o, {100, 100}).has_value());
  std::filesystem::remove_all(folder);
}
