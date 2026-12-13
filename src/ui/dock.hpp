#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace obsunix::ui {

inline constexpr float kStatusH = 28;

enum Panel : std::size_t { Scenes, Sources, Mixer, Destinations, Controls, PanelCount };
inline constexpr std::array<const char*, PanelCount> kPanelNames{
    "Scenes", "Sources", "Audio mixer", "Destinations", "Controls"};

// Dimensions are logical pixels. Store shares of the surplus so a smaller
// window can always give every visible panel its minimum usable width.
struct Dock {
  static constexpr std::array<float, PanelCount> minimum{154, 212, 178, 201, 195};
  static constexpr float min_height = 258;
  static constexpr float min_stage = 292;  // toolbar and previews

  std::array<bool, PanelCount> visible{true, true, true, true, true};
  std::array<float, PanelCount> weight{14, 23, 23, 22, 18};
  float preferred_height = 0;  // zero follows the window

  std::size_t next(std::size_t i) const {
    while (i < PanelCount && !visible[i]) ++i;
    return i;
  }

  float height(float available) const {
    if (next(0) == PanelCount) return 0;
    const float automatic = std::min(350.0f, std::round(available * 0.33f));
    return std::clamp(preferred_height > 0 ? preferred_height : automatic,
                      min_height, std::max(min_height, available - min_stage));
  }

  float visible_weight() const {
    float sum = 0;
    for (auto i = next(0); i < PanelCount; i = next(i + 1)) sum += weight[i];
    return sum;
  }

  float pixels_per_unit(float width) const {
    const float sum = visible_weight();
    for (auto i = next(0); i < PanelCount; i = next(i + 1)) {
      width -= minimum[i];
    }
    return sum > 0 ? std::max(0.0f, width) / sum : 0;
  }

  void resize(std::size_t left, float delta, float width) {
    const auto right = next(left + 1);
    const float unit = pixels_per_unit(width);
    if (right == PanelCount || unit <= 0) return;
    const float change = std::clamp(delta / unit, -weight[left], weight[right]);
    weight[left] += change;
    weight[right] -= change;
  }

  void toggle(std::size_t i) {
    visible[i] = !visible[i];
    // A panel dragged to minimum can become the only remaining panel.
    if (next(0) != PanelCount && visible_weight() == 0) weight = Dock{}.weight;
  }
};

}  // namespace obsunix::ui
