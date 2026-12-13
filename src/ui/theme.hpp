#pragma once

#include <cmath>

#include "draw.hpp"

namespace obsunix::ui::theme {

inline constexpr const char* kFontFamily = "sans-serif";
inline constexpr Color kDefaultAccent = rgb(0xff7800);

// The Settings portal uses out-of-range sRGB components for an unset accent.
inline Color desktop_accent(double r, double g, double b) {
  const auto valid = [](double v) { return v >= 0 && v <= 1; };
  if (!valid(r) || !valid(g) || !valid(b)) return kDefaultAccent;
  const auto channel = [](double v) { return static_cast<std::uint8_t>(std::lround(v * 255)); };
  return {channel(r), channel(g), channel(b)};
}

struct Palette {
  Color window, surface, bar, raised, hover, border, divider;
  Color text, dim, disabled;
  Color good, warn, bad, record, backdrop;
  Color accent, accent_hover, focus, on_accent, accent_text, selection, primary, muted_accent;

  bool operator==(const Palette&) const = default;
};

inline Color mix(Color a, Color b, float fraction) {
  const auto part = [fraction](int x, int y) {
    return static_cast<std::uint8_t>(std::lround(x + (y - x) * fraction));
  };
  return {part(a.r, b.r), part(a.g, b.g), part(a.b, b.b)};
}

inline double luminance(Color c) {
  const auto linear = [](int channel) {
    const double value = channel / 255.0;
    return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b);
}

inline double contrast(Color a, Color b) {
  const double x = luminance(a), y = luminance(b);
  return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

// Keep the desktop accent for solid controls. Adjust its text and focus
// variants for readability, even when the accent is almost black or white.
inline Palette palette(bool light, Color accent = kDefaultAccent) {
  const auto base = [light](unsigned dark, unsigned pale) { return rgb(light ? pale : dark); };
  const Color surface = base(0x1d1d20, 0xffffff);
  const Color text = base(0xffffff, 0x202024);
  const auto readable = [text](Color color, Color background, double ratio) {
    for (int i = 0; i < 10 && contrast(color, background) < ratio; ++i) {
      color = mix(color, text, 0.20f);
    }
    return color;
  };
  const Color focus = readable(accent, surface, 3.0);
  const Color selection = mix(surface, focus, light ? 0.16f : 0.22f);
  const Color black = rgb(0x000000), white = rgb(0xffffff);
  const bool dark_ink = contrast(accent, black) > contrast(accent, white);
  return {
      .window = base(0x151517, 0xf3f3f5),
      .surface = surface,
      .bar = base(0x232326, 0xfafafa),
      .raised = base(0x36363a, 0xe9e9ec),
      .hover = base(0x424247, 0xdddddf),
      .border = base(0x48484d, 0xbebec4),
      .divider = base(0x333337, 0xd6d6db),
      .text = text,
      .dim = base(0xb5b5ba, 0x56565e),
      .disabled = base(0x88888e, 0x77777e),
      .good = base(0x57e389, 0x18763a),
      .warn = base(0xf8e45c, 0x925400),
      .bad = base(0xff7b63, 0xb51b29),
      .record = rgb(0xc01c28),
      .backdrop = base(0x0b0b0c, 0xffffff),
      .accent = accent,
      .accent_hover = mix(accent, dark_ink ? white : black, 0.12f),
      .focus = focus,
      .on_accent = dark_ink ? black : white,
      .accent_text = readable(accent, selection, 4.5),
      .selection = selection,
      .primary = mix(surface, focus, 0.12f),
      .muted_accent = mix(surface, focus, 0.48f),
  };
}

// Adwaita Dark with the original OBSUnix orange when no preference is set.
inline const Palette kDefault = palette(false);

}  // namespace obsunix::ui::theme
