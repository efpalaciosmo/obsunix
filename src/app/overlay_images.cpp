#include "overlay_images.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "obsunix/scene.hpp"
#ifdef OBSUNIX_APP_HAVE_OVERLAYS
#include "obsunix/media/overlay_raster.hpp"
#endif

namespace obsunix::app {
namespace {

constexpr std::uintmax_t kLargestFile = 64u * 1024 * 1024;

bool drawable(const std::filesystem::path& file, const std::vector<char>& bytes) {
#ifdef OBSUNIX_APP_HAVE_OVERLAYS
  (void)bytes;
  Overlay overlay;
  overlay.kind = OverlayKind::Image;
  overlay.content = file.string();
  return media::make_overlay_rasterizer()->render(overlay, {32, 32}).has_value();
#else
  (void)file;
  return bytes.size() > 8 && (std::memcmp(bytes.data(), "\x89PNG", 4) == 0 ||
                              std::memcmp(bytes.data(), "\xff\xd8", 2) == 0);
#endif
}

}  // namespace

std::filesystem::path default_overlay_folder() {
  if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data == '/') {
    return std::filesystem::path(data) / "obsunix" / "overlays";
  }
  if (const char* home = std::getenv("HOME"); home && *home == '/') {
    return std::filesystem::path(home) / ".local" / "share" / "obsunix" / "overlays";
  }
  return {};
}

std::filesystem::path import_overlay_image(const std::filesystem::path& file,
                                           const std::filesystem::path& folder) {
  std::error_code error;
  if (folder.empty() || !std::filesystem::is_regular_file(file, error)) return {};
  const auto size = std::filesystem::file_size(file, error);
  if (error || size == 0 || size > kLargestFile) return {};
  std::ifstream in(file, std::ios::binary);
  const std::vector<char> bytes{std::istreambuf_iterator<char>(in), {}};
  if (bytes.size() != size || !drawable(file, bytes)) return {};

  std::uint64_t hash = 14695981039346656037ull;  // FNV-1a
  for (const char c : bytes) {
    hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
  }
  std::array<char, 17> name{};
  for (std::size_t i = 0; i < 16; ++i) name[i] = "0123456789abcdef"[(hash >> (60 - 4 * i)) & 15];

  std::string leaf = file.filename().string();
  std::replace_if(
      leaf.begin(), leaf.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; }, '_');
  const auto target = folder / name.data() / leaf;
  if (target.native().size() > kMaxOverlayText) return {};
  std::filesystem::create_directories(target.parent_path(), error);
  if (error) return {};
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  return out ? target : std::filesystem::path{};
}

}  // namespace obsunix::app
