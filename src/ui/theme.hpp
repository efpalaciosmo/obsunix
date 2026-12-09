#pragma once

#include "draw.hpp"

namespace obsunix::ui::theme {

// Adwaita Dark with the orange accent used across the desktop.
inline constexpr Color kWindow = rgb(0x151517);
inline constexpr Color kSurface = rgb(0x1d1d20);
inline constexpr Color kRaised = rgb(0x36363a);
inline constexpr Color kRaisedHover = rgb(0x424247);
inline constexpr Color kBorder = rgb(0x48484d);
inline constexpr Color kAccent = rgb(0xff7800);
inline constexpr Color kAccentText = rgb(0xff9c5b);
inline constexpr Color kOnAccent = rgb(0x1d1d20);
inline constexpr Color kText = rgb(0xffffff);
inline constexpr Color kTextDim = rgb(0xa8a8ad);
inline constexpr Color kTextDisabled = rgb(0x6b6b70);
inline constexpr Color kGood = rgb(0x57e389);
inline constexpr Color kWarn = rgb(0xf8e45c);
inline constexpr Color kBad = rgb(0xff7b63);
inline constexpr Color kRecord = rgb(0xe01b24);
inline constexpr Color kPreviewBackdrop = rgb(0x0b0b0c);

inline constexpr const char* kFontFamily = "JetBrainsMono Nerd Font";

}  // namespace obsunix::ui::theme
