#include <algorithm>
#include <array>
#include <thread>

#include "obsunix/testing/mini_test.hpp"
#include "screen_frame_pool.hpp"

using namespace obsunix;
using namespace obsunix::screencast;

namespace {
constexpr std::array first_pixels{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
constexpr std::array second_pixels{std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}};
}  // namespace

OBSUNIX_TEST(screen_frame_pool_reuses_bytes_only_after_the_last_reader_releases_them) {
  ScreenFramePool pool;
  auto first = pool.copy(first_pixels);
  const auto* first_address = first->bytes().data();
  auto reader = first;
  first.reset();

  const auto second = pool.copy(second_pixels);
  CHECK(second->bytes().data() != first_address);
  CHECK(std::ranges::equal(reader->bytes(), first_pixels));

  std::thread release([frame = std::move(reader)]() mutable { frame.reset(); });
  release.join();
  const auto third = pool.copy(second_pixels);
  CHECK(third->bytes().data() == first_address);
  CHECK(std::ranges::equal(third->bytes(), second_pixels));
}

OBSUNIX_TEST(screen_frames_survive_resize_and_receiver_destruction) {
  constexpr std::array resized_pixels{std::byte{9}, std::byte{10}};
  std::shared_ptr<const FrameStorage> first, resized;
  {
    ScreenFramePool pool;
    first = pool.copy(first_pixels);
    auto old_spare = pool.copy(second_pixels);
    old_spare.reset();
    resized = pool.copy(resized_pixels);
    CHECK_EQ(resized->bytes().size(), resized_pixels.size());
  }
  CHECK(std::ranges::equal(first->bytes(), first_pixels));
  CHECK(std::ranges::equal(resized->bytes(), resized_pixels));
}
