#include <cmath>
#include <cstdlib>
#include <vector>

#include "obsunix/devices/video_convert.hpp"
#include "obsunix/testing/mini_test.hpp"

#ifdef OBSUNIX_DEVICES_HAVE_TURBOJPEG
#include <turbojpeg.h>
#endif

using namespace obsunix::devices;

namespace {

struct Px { int b, g, r, a; };

Px at(const std::vector<std::uint8_t>& bgra, std::size_t stride, int x, int y) {
  const auto* p = bgra.data() + y * stride + x * 4;
  return {p[0], p[1], p[2], p[3]};
}

bool near(Px p, int b, int g, int r, int tol = 3) {
  return std::abs(p.b - b) <= tol && std::abs(p.g - g) <= tol && std::abs(p.r - r) <= tol &&
         p.a == 255;
}

}  // namespace

OBSUNIX_TEST(yuy2_converts_known_colors) {
  // One YUY2 macropixel is two pixels sharing U and V: here white and black.
  const std::vector<std::uint8_t> yuy2 = {235, 128, 16, 128};
  std::vector<std::uint8_t> out(2 * 4);
  yuy2_to_bgra(yuy2.data(), 4, 2, 1, out.data(), 8);
  CHECK(near(at(out, 8, 0, 0), 255, 255, 255));
  CHECK(near(at(out, 8, 1, 0), 0, 0, 0));

  const std::vector<std::uint8_t> red = {81, 90, 81, 240};  // two red pixels
  yuy2_to_bgra(red.data(), 4, 2, 1, out.data(), 8);
  CHECK(near(at(out, 8, 0, 0), 0, 0, 255, 4));
  CHECK(near(at(out, 8, 1, 0), 0, 0, 255, 4));
  const std::vector<std::uint8_t> blue = {41, 240, 41, 110};  // BT.601 blue
  yuy2_to_bgra(blue.data(), 4, 2, 1, out.data(), 8);
  CHECK(near(at(out, 8, 0, 0), 255, 0, 0, 4));
}

OBSUNIX_TEST(conversion_keeps_left_and_right_where_they_are) {
  // Nothing in the conversion mirrors the picture: pixel 0 of the source is
  // pixel 0 of the output. (White on the left, black on the right.)
  const std::vector<std::uint8_t> yuy2 = {235, 128, 16, 128};
  std::vector<std::uint8_t> out(2 * 4);
  yuy2_to_bgra(yuy2.data(), 4, 2, 1, out.data(), 8);
  CHECK(at(out, 8, 0, 0).r > 200);
  CHECK(at(out, 8, 1, 0).r < 50);

  const std::vector<std::uint8_t> y = {235, 16, 235, 16};  // NV12 2x2: white|black
  const std::vector<std::uint8_t> uv = {128, 128};
  std::vector<std::uint8_t> nv(2 * 2 * 4);
  nv12_to_bgra(y.data(), 2, uv.data(), 2, 2, 2, nv.data(), 8);
  CHECK(at(nv, 8, 0, 1).r > 200);
  CHECK(at(nv, 8, 1, 1).r < 50);
}

OBSUNIX_TEST(flip_horizontal_mirrors_each_row_and_respects_the_stride) {
  // Width 3 (odd: the middle pixel stays), stride 16 (padding after 12 bytes).
  std::vector<std::uint8_t> img(2 * 16, 0xEE);
  for (int row = 0; row < 2; ++row) {
    for (int x = 0; x < 3; ++x) {
      for (int k = 0; k < 4; ++k) img[row * 16 + x * 4 + k] = static_cast<std::uint8_t>(row * 100 + x * 10 + k);
    }
  }
  flip_horizontal_4bpp(img.data(), 16, 3, 2);
  for (int row = 0; row < 2; ++row) {
    for (int x = 0; x < 3; ++x) {
      for (int k = 0; k < 4; ++k) {
        CHECK_EQ(int{img[row * 16 + x * 4 + k]}, row * 100 + (2 - x) * 10 + k);
      }
    }
    for (int pad = 12; pad < 16; ++pad) CHECK_EQ(int{img[row * 16 + pad]}, 0xEE);  // untouched
  }
}

OBSUNIX_TEST(yuy2_honors_the_row_stride_and_an_odd_width) {
  // Width 3, source stride 8 (padding after each row), two rows.
  std::vector<std::uint8_t> src(16, 0);
  const std::uint8_t white[4] = {235, 128, 235, 128};
  const std::uint8_t black[4] = {16, 128, 16, 128};
  for (int i = 0; i < 4; ++i) { src[i] = white[i]; src[4 + i] = white[i]; src[8 + i] = black[i]; src[12 + i] = black[i]; }
  std::vector<std::uint8_t> out(3 * 4 * 2, 7);
  yuy2_to_bgra(src.data(), 8, 3, 2, out.data(), 12);
  CHECK(near(at(out, 12, 2, 0), 255, 255, 255));  // the odd last pixel is written
  CHECK(near(at(out, 12, 0, 1), 0, 0, 0));        // row 1 starts at the stride, not the width
}

OBSUNIX_TEST(nv12_converts_known_colors_with_half_resolution_chroma) {
  // 2x2: Y plane (stride 2) then one U V pair for the four pixels.
  const std::vector<std::uint8_t> y = {235, 235, 235, 235};
  const std::vector<std::uint8_t> uv = {128, 128};
  std::vector<std::uint8_t> out(2 * 2 * 4);
  nv12_to_bgra(y.data(), 2, uv.data(), 2, 2, 2, out.data(), 8);
  for (int row = 0; row < 2; ++row) {
    for (int x = 0; x < 2; ++x) CHECK(near(at(out, 8, x, row), 255, 255, 255));
  }
  const std::vector<std::uint8_t> ry = {81, 81, 81, 81};
  const std::vector<std::uint8_t> ruv = {90, 240};
  nv12_to_bgra(ry.data(), 2, ruv.data(), 2, 2, 2, out.data(), 8);
  CHECK(near(at(out, 8, 1, 1), 0, 0, 255, 4));
}

#ifdef OBSUNIX_DEVICES_HAVE_TURBOJPEG
OBSUNIX_TEST(mjpeg_decodes_a_frame_to_opaque_bgra_and_rejects_garbage) {
  constexpr int W = 64, H = 48;
  std::vector<unsigned char> rgb(W * H * 3);
  for (int i = 0; i < W * H; ++i) { rgb[i * 3] = 255; rgb[i * 3 + 1] = 120; rgb[i * 3 + 2] = 0; }  // orange
  tjhandle c = tj3Init(TJINIT_COMPRESS);
  REQUIRE(c != nullptr);
  tj3Set(c, TJPARAM_QUALITY, 95);
  tj3Set(c, TJPARAM_SUBSAMP, TJSAMP_444);
  unsigned char* jpeg = nullptr;
  size_t jpeg_size = 0;
  REQUIRE_EQ(tj3Compress8(c, rgb.data(), W, 0, H, TJPF_RGB, &jpeg, &jpeg_size), 0);

  auto decoder = make_mjpeg_decoder();
  REQUIRE(decoder != nullptr);
  std::vector<std::byte> out;
  std::uint32_t w = 0, h = 0;
  REQUIRE(decoder->decode(jpeg, jpeg_size, out, w, h));
  CHECK_EQ(w, 64u);
  CHECK_EQ(h, 48u);
  REQUIRE_EQ(out.size(), std::size_t{64 * 48 * 4});
  const auto* p = reinterpret_cast<const std::uint8_t*>(out.data());
  CHECK(std::abs(p[0] - 0) <= 4 && std::abs(p[1] - 120) <= 4 && std::abs(p[2] - 255) <= 4);  // B G R
  CHECK_EQ(int{p[3]}, 255);

  // Left stays left: a red left half and a blue right half decode that way.
  std::vector<unsigned char> halves(W * H * 3);
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      unsigned char* px = &halves[(y * W + x) * 3];
      px[0] = x < W / 2 ? 255 : 0;
      px[1] = 0;
      px[2] = x < W / 2 ? 0 : 255;
    }
  }
  unsigned char* jpeg2 = nullptr;
  size_t jpeg2_size = 0;
  REQUIRE_EQ(tj3Compress8(c, halves.data(), W, 0, H, TJPF_RGB, &jpeg2, &jpeg2_size), 0);
  REQUIRE(decoder->decode(jpeg2, jpeg2_size, out, w, h));
  const auto* q = reinterpret_cast<const std::uint8_t*>(out.data());
  CHECK(q[(24 * W + 8) * 4 + 2] > 200);   // left: red channel high
  CHECK(q[(24 * W + 56) * 4 + 0] > 200);  // right: blue channel high
  tj3Free(jpeg2);

  // Webcams append padding after the last marker: libjpeg only warns, and the
  // frame is still good.
  std::vector<unsigned char> padded(jpeg, jpeg + jpeg_size);
  padded.insert(padded.end() - 2, 900, 0x00);  // before the closing marker
  CHECK(decoder->decode(padded.data(), padded.size(), out, w, h));
  CHECK_EQ(w, 64u);

  // Noise and an empty frame are rejected; the decoder keeps working.
  const std::uint8_t junk[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  CHECK(!decoder->decode(junk, sizeof junk, out, w, h));
  CHECK(!decoder->decode(jpeg, 0, out, w, h));
  CHECK(decoder->decode(jpeg, jpeg_size, out, w, h));
  tj3Free(jpeg);
  tj3Destroy(c);
}
#endif
