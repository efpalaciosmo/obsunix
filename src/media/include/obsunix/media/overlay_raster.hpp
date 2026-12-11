#pragma once

// Draws overlays: text with Pango, PNG images with cairo and JPEG with
// libjpeg-turbo. All of them stay inside the implementation.

#include <memory>
#include <string>

#include "obsunix/media/compositor.hpp"

namespace obsunix::media {

// `font_family` is what text overlays are set in; fontconfig substitutes it when
// it is not installed.
std::shared_ptr<OverlayRasterizer> make_overlay_rasterizer(
    std::string font_family = "JetBrainsMono Nerd Font");

}  // namespace obsunix::media
