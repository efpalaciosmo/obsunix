#include "font.hpp"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_OUTLINE_H
#include FT_SYNTHESIS_H

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

namespace obsunix::ui {

struct Font::Impl {
  FT_Library library = nullptr;
  FT_Face regular = nullptr;
  FT_Face bold = nullptr;
  bool synthetic_bold = false;
  std::string description;
  mutable std::mutex mutex;
  mutable std::map<std::uint64_t, Glyph> cache;

  ~Impl() {
    if (bold && bold != regular) FT_Done_Face(bold);
    if (regular) FT_Done_Face(regular);
    if (library) FT_Done_FreeType(library);
  }
};

namespace {

struct Match {
  std::string file;
  int index = 0;
  std::string family;
};

std::optional<Match> match(const std::string& family, bool bold) {
  if (!FcInit()) return std::nullopt;
  FcPattern* pattern = FcPatternCreate();
  FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
  FcPatternAddInteger(pattern, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
  FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
  FcDefaultSubstitute(pattern);
  FcResult result;
  FcPattern* found = FcFontMatch(nullptr, pattern, &result);
  std::optional<Match> out;
  if (found) {
    FcChar8* file = nullptr;
    int index = 0;
    FcChar8* fam = nullptr;
    if (FcPatternGetString(found, FC_FILE, 0, &file) == FcResultMatch) {
      FcPatternGetInteger(found, FC_INDEX, 0, &index);
      FcPatternGetString(found, FC_FAMILY, 0, &fam);
      out = Match{reinterpret_cast<const char*>(file), index,
                  fam ? reinterpret_cast<const char*>(fam) : ""};
    }
    FcPatternDestroy(found);
  }
  FcPatternDestroy(pattern);
  return out;
}

std::uint64_t key(char32_t cp, int px, bool bold) {
  return (static_cast<std::uint64_t>(cp) << 16) | (static_cast<std::uint64_t>(px & 0x7FFF) << 1) |
         (bold ? 1u : 0u);
}

}  // namespace

Font::Font() : impl_(std::make_unique<Impl>()) {}
Font::~Font() = default;

int Font::pixel_size(float px) { return std::max(1, static_cast<int>(std::lround(px))); }

std::unique_ptr<Font> Font::open(const std::string& family) {
  auto reg = match(family, false);
  if (!reg) return nullptr;
  auto bold = match(family, true);

  std::unique_ptr<Font> font(new Font());
  auto& impl = *font->impl_;
  if (FT_Init_FreeType(&impl.library) != 0) return nullptr;
  if (FT_New_Face(impl.library, reg->file.c_str(), reg->index, &impl.regular) != 0) return nullptr;
  impl.description = reg->family;
  if (bold && (bold->file != reg->file || bold->index != reg->index) &&
      FT_New_Face(impl.library, bold->file.c_str(), bold->index, &impl.bold) == 0) {
    impl.synthetic_bold = false;
  } else {
    impl.bold = impl.regular;
    impl.synthetic_bold = true;
  }
  return font;
}

const std::string& Font::description() const { return impl_->description; }

const Glyph& Font::glyph(char32_t cp, int px, bool bold) const {
  std::lock_guard lock(impl_->mutex);
  const auto k = key(cp, px, bold);
  if (auto it = impl_->cache.find(k); it != impl_->cache.end()) return it->second;

  Glyph g;
  FT_Face face = bold ? impl_->bold : impl_->regular;
  FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(px));
  FT_UInt index = FT_Get_Char_Index(face, cp);
  if (index == 0 && cp != U' ') {
    // Missing glyph: take the space's advance and draw nothing.
    index = FT_Get_Char_Index(face, U' ');
  }
  if (FT_Load_Glyph(face, index, FT_LOAD_NO_HINTING) == 0) {
    if (bold && impl_->synthetic_bold) FT_GlyphSlot_Embolden(face->glyph);
    g.advance = static_cast<float>(face->glyph->advance.x) / 64.0f;
    if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) == 0) {
      const auto& bm = face->glyph->bitmap;
      g.width = static_cast<int>(bm.width);
      g.height = static_cast<int>(bm.rows);
      g.left = face->glyph->bitmap_left;
      g.top = face->glyph->bitmap_top;
      g.alpha.resize(static_cast<std::size_t>(g.width) * static_cast<std::size_t>(g.height));
      for (int y = 0; y < g.height; ++y) {
        const auto* src = bm.buffer + static_cast<std::ptrdiff_t>(y) * bm.pitch;
        std::copy(src, src + g.width, g.alpha.begin() + static_cast<std::ptrdiff_t>(y) * g.width);
      }
    }
  }
  return impl_->cache.emplace(k, std::move(g)).first->second;
}

float Font::width(std::string_view utf8, float px, bool bold) const {
  const int size = pixel_size(px);
  float w = 0;
  for (std::size_t i = 0; i < utf8.size();) w += glyph(utf8_decode(utf8, i), size, bold).advance;
  return w;
}

float Font::ascent(int px) const {
  std::lock_guard lock(impl_->mutex);
  FT_Set_Pixel_Sizes(impl_->regular, 0, static_cast<FT_UInt>(px));
  return static_cast<float>(impl_->regular->size->metrics.ascender) / 64.0f;
}

float Font::descent(int px) const {
  std::lock_guard lock(impl_->mutex);
  FT_Set_Pixel_Sizes(impl_->regular, 0, static_cast<FT_UInt>(px));
  return -static_cast<float>(impl_->regular->size->metrics.descender) / 64.0f;
}

float Font::line_height(float px) const {
  const int size = pixel_size(px);
  return ascent(size) + descent(size);
}

}  // namespace obsunix::ui
