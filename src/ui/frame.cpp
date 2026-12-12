#include "frame.hpp"

#include <algorithm>
#include <cmath>

#include "layers.hpp"
#include "theme.hpp"

namespace obsunix::ui {
namespace {

using namespace theme;

constexpr float kMargin = 12;
constexpr float kGap = 10;
constexpr float kStatusH = 28;
constexpr float kPad = 12;
constexpr float kRadius = 10;
constexpr float kLayoutBarH = 36;
constexpr float kSourcesH = 242;
constexpr float kLayersH = 238;
constexpr float kShortLayersH = 206;  // without the two hint lines
constexpr float kSceneRowH = 30;
constexpr float kDestinationRowH = 52;
constexpr float kPagerH = 24;
constexpr float kRowEnd = 34;  // of an audio row, for its remove button
constexpr float kVideoH = 62;
// Below this a source column cannot hold two worded buttons.
constexpr float kNarrowColumn = 160;
constexpr float kFont = 13;
constexpr float kSmall = 12;
constexpr float kLine = 16;  // of a kSmall paragraph

Color tone_color(Tone t) {
  switch (t) {
    case Tone::Neutral: return kTextDim;
    case Tone::Accent: return kAccentText;
    case Tone::Good: return kGood;
    case Tone::Warn: return kWarn;
    case Tone::Bad: return kBad;
  }
  return kTextDim;
}

class Builder {
 public:
  explicit Builder(const FrameInputs& in) : in_(in), v_(in.view) {}

  Frame build() {
    const float W = std::max(in_.size.w, 1.0f);
    const float H = std::max(in_.size.h, 1.0f);
    fill({0, 0, W, H}, kWindow);

    const float content_h = H - kStatusH - 2 * kMargin;
    const float left_w = std::floor(std::clamp(W * 0.19f, 216.0f, 264.0f));
    const float right_w = std::floor(std::clamp(W * 0.27f, 300.0f, 390.0f));
    const float center_w = std::max(0.0f, W - 2 * kMargin - 2 * kGap - left_w - right_w);
    const float center_x = kMargin + left_w + kGap;
    const float right_x = center_x + center_w + kGap;

    // Left column: scenes, their overlays, and the layers of the canvas being
    // edited.
    const float layers_h = content_h < 700 ? kShortLayersH : kLayersH;
    const float rest = content_h - layers_h - 2 * kGap;
    const float overlays_h = std::floor(std::clamp(rest * 0.45f, 144.0f, 250.0f));
    const float scenes_h = std::max(150.0f, rest - overlays_h);
    scenes_card({kMargin, kMargin, left_w, scenes_h});
    overlays_card({kMargin, kMargin + scenes_h + kGap, left_w, overlays_h});
    layers_card({kMargin, kMargin + scenes_h + overlays_h + 2 * kGap, left_w, layers_h});

    // Center: presets, both canvases, sources and audio.
    layout_bar({center_x, kMargin, center_w, kLayoutBarH});
    const float preview_y = kMargin + kLayoutBarH + kGap;
    const float preview_h = std::max(160.0f, content_h - kLayoutBarH - 2 * kGap - kSourcesH);
    preview_card({center_x, preview_y, center_w, preview_h});
    sources_card({center_x, preview_y + preview_h + kGap, center_w, kSourcesH});

    // Right column: video format, recording, then the broadcast.
    video_card({right_x, kMargin, right_w, kVideoH});
    const float rec_y = kMargin + kVideoH + kGap;
    const float rec_h = recording_card({right_x, rec_y, right_w, content_h - kVideoH - kGap});
    broadcast_card({right_x, rec_y + rec_h + kGap, right_w,
                    content_h - kVideoH - rec_h - 2 * kGap});

    status_bar({0, H - kStatusH, W, kStatusH});

    // Overlays last so they sit on top; they are modal for hit testing.
    if (v_.dialog) {
      dialog(W, H);
    } else if (v_.preflight) {
      preflight(W, H);
    } else if (v_.editor) {
      editor(W, H);
    } else if (v_.prompt) {
      prompt(W, H);
    } else if (v_.overlay_editor) {
      overlay_editor(W, H);
    } else if (v_.video_dialog) {
      video_dialog(W, H);
    } else if (v_.accounts_dialog) {
      accounts_dialog(W, H);
    } else if (v_.menu) {
      menu();
    }
    return std::move(frame_);
  }

 private:
  // ---- measuring and primitives ----

  float tw(std::string_view s, float size, bool bold = false) const {
    return in_.metrics.width(s, size * in_.scale, bold) / in_.scale;
  }
  WidthFn width_fn(float size, bool bold) const {
    return [this, size, bold](std::string_view s) { return tw(s, size, bold); };
  }

  void fill(Rect r, Color c, float radius = 0) { frame_.ops.push_back(FillRect{r, c, radius}); }
  void stroke(Rect r, Color c, float w = 1, float radius = 0) {
    frame_.ops.push_back(StrokeRect{r, c, w, radius});
  }
  void text(std::string s, Rect box, Color color, float size = kFont, bool bold = false,
            TextAlign align = TextAlign::Left) {
    if (s.empty() || box.w <= 0) return;
    s = ellipsize(width_fn(size, bold), s, box.w);
    if (s.empty()) return;
    frame_.ops.push_back(Text{std::move(s), box, size, bold, color, align});
  }
  // Wrapped paragraph; returns the height used.
  float paragraph(const std::string& s, Rect box, Color color, float size, std::size_t max_lines) {
    if (s.empty()) return 0;
    const float lh = std::round(size * 1.35f);
    const auto lines = wrap(width_fn(size, false), s, box.w, max_lines);
    float y = box.y;
    for (const auto& line : lines) {
      if (y + lh > box.bottom() + 0.5f) break;
      frame_.ops.push_back(Text{line, {box.x, y, box.w, lh}, size, false, color, TextAlign::Left});
      y += lh;
    }
    return y - box.y;
  }

  bool focused(ControlId id) const { return in_.focus && *in_.focus == id; }
  bool hovered(ControlId id) const { return in_.hover && *in_.hover == id; }
  void add_hit(ControlId id, Rect r) { frame_.hits.push_back({id, r}); }
  void focus_ring(Rect r, float radius) {
    stroke({r.x - 2, r.y - 2, r.w + 4, r.h + 4}, kAccent, 2, radius + 2);
  }

  void card(Rect r, const std::string& title) {
    fill(r, kSurface, kRadius);
    if (!title.empty()) {
      text(title, {r.x + kPad, r.y + 8, r.w - 2 * kPad, 20}, kTextDim, kSmall, true);
    }
  }

  // ---- widgets ----

  enum class Style { Normal, Primary, Danger };

  void button(ControlId id, Rect r, const Button& b, Style style = Style::Normal) {
    Color bg = hovered(id) ? kRaisedHover : kRaised;
    Color fg = kText;
    if (!b.enabled) {
      bg = kRaised.with_alpha(110);
      fg = kTextDisabled;
    } else if (b.active || style == Style::Danger) {
      if (b.tone == Tone::Bad || style == Style::Danger) {
        bg = hovered(id) ? rgb(0xf0383f) : kRecord;
        fg = kText;
      }
    } else if (style == Style::Primary) {
      bg = hovered(id) ? rgb(0xff8f2e) : kAccent;
      fg = kOnAccent;
    }
    fill(r, bg, 8);
    std::string label = b.label;
    if (b.pending && b.enabled) fg = kAccentText;
    if (b.pending && !label.empty() && label.compare(label.size() > 3 ? label.size() - 3 : 0, 3, "\xE2\x80\xA6") != 0) {
      label += "\xE2\x80\xA6";
    }
    text(label, {r.x + 8, r.y, r.w - 16, r.h}, fg, kFont, true, TextAlign::Center);
    if (b.pending) stroke(r, kAccent, 1, 8);
    if (focused(id)) focus_ring(r, 8);
    if (b.enabled) add_hit(id, r);
  }

  void badge(float right, float y, const Badge& b, float max_w) {
    if (b.text.empty()) return;
    const Color c = tone_color(b.tone);
    const float text_w = std::min(tw(b.text, kSmall, true), max_w - 26);
    const float w = text_w + 26;
    const Rect r{right - w, y, w, 20};
    fill(r, c.with_alpha(36), 10);
    fill({r.x + 8, r.y + 7, 6, 6}, c, 3);
    text(b.text, {r.x + 18, r.y, r.w - 22, r.h}, c, kSmall, true);
  }

  // A single-line text field with its label above. Returns nothing; registers
  // the control when enabled.
  void field(ControlId id, Rect r, const FieldView& f) {
    text(f.label, {r.x, r.y, r.w, 16}, kTextDim, kSmall);
    const Rect box{r.x, r.y + 18, r.w, 32};
    const bool is_focused = focused(id);
    fill(box, f.enabled ? kWindow : kWindow.with_alpha(140), 8);
    stroke(box, is_focused ? kAccent : kBorder, is_focused ? 2 : 1, 8);
    const float avail = box.w - 20;
    const Rect inner{box.x + 10, box.y, avail, box.h};
    if (f.text.empty()) {
      text(f.placeholder, inner, kTextDisabled, kFont);
    } else {
      // Keep the caret in view: drop leading characters until the text before
      // the caret fits.
      std::size_t start = 0;
      const std::size_t cursor = std::min(f.cursor, f.text.size());
      while (start < cursor && tw(std::string_view(f.text).substr(start, cursor - start), kFont) > avail - 4) {
        start = utf8_next(f.text, start);
      }
      const auto visible = f.text.substr(start);
      text(visible, inner, f.enabled ? kText : kTextDim, kFont);
      if (is_focused && f.enabled) {
        const float cx = inner.x + tw(std::string_view(f.text).substr(start, cursor - start), kFont);
        fill({std::min(cx, inner.right() - 1), box.y + 7, 1.5f, box.h - 14}, kAccentText);
      }
    }
    if (is_focused && f.enabled && f.text.empty()) fill({inner.x, box.y + 7, 1.5f, box.h - 14}, kAccentText);
    if (f.enabled) add_hit(id, box);
  }

  // A small on/off switch. The state is also in the button's label.
  void toggle(ControlId id, Rect r, const Button& b) {
    const Rect track{r.x, r.y + (r.h - 18) / 2, 34, 18};
    fill(track, b.active ? kAccent : (hovered(id) ? kRaisedHover : kBorder), 9);
    fill({b.active ? track.right() - 16 : track.x + 2, track.y + 2, 14, 14},
         b.active ? kOnAccent : kText, 7);
    if (b.pending) stroke(track, kAccentText, 1.5f, 9);
    if (focused(id)) focus_ring(track, 9);
    if (b.enabled) add_hit(id, r);
  }

  void segment(ControlId id, Rect r, const std::string& label, bool selected, bool pending = false) {
    const Color bg = selected ? kAccent : (hovered(id) ? kRaisedHover : kRaised.with_alpha(0));
    fill(r, bg, 8);
    if (pending) stroke(r, kAccent, 1.5f, 8);
    text(label + (pending ? "\xE2\x80\xA6" : ""), {r.x + 2, r.y, r.w - 4, r.h},
         selected ? kOnAccent : kText, kFont, true, TextAlign::Center);
    if (focused(id)) focus_ring(r, 8);
    add_hit(id, r);
  }

  // Previous and next page of a list that does not fit.
  void pager(Action action, Rect r, std::size_t first, std::size_t last, std::size_t previous,
             std::size_t count) {
    const float bw = 28;
    const auto arrow = [&](Rect box, const char* glyph, bool enabled, std::size_t target) {
      const ControlId id = control(action, static_cast<std::int64_t>(target));
      fill(box, enabled && hovered(id) ? kRaisedHover : kRaised.with_alpha(enabled ? 255 : 90), 6);
      text(glyph, box, enabled ? kText : kTextDisabled, 15, true, TextAlign::Center);
      if (enabled) {
        if (focused(id)) focus_ring(box, 6);
        add_hit(id, box);
      }
    };
    arrow({r.x, r.y, bw, r.h}, "\xE2\x80\xB9", first > 0, previous);
    arrow({r.right() - bw, r.y, bw, r.h}, "\xE2\x80\xBA", last < count, last);
    text(std::to_string(first + 1) + "\xE2\x80\x93" + std::to_string(last) + " of " + std::to_string(count),
         {r.x + bw, r.y, r.w - 2 * bw, r.h}, kTextDim, kSmall, false, TextAlign::Center);
  }

  // ---- regions ----

  void scenes_card(Rect r) {
    card(r, "SCENES");
    const float x = r.x + kPad - 2;
    const float w = r.w - 2 * (kPad - 2);
    const auto& s = v_.scenes;
    button(control(Action::UndoScene), {x + w - 118, r.y + 4, 56, 24}, s.undo);
    button(control(Action::RedoScene), {x + w - 56, r.y + 4, 56, 24}, s.redo);

    const float button_h = 28;
    const float buttons_y = r.bottom() - 10 - 2 * button_h - 6;
    const float half = (w - 6) / 2;
    button(control(Action::NewScene), {x, buttons_y, half, button_h}, s.create);
    button(control(Action::DuplicateScene), {x + half + 6, buttons_y, half, button_h}, s.duplicate);
    button(control(Action::RenameScene), {x, buttons_y + button_h + 6, half, button_h}, s.rename);
    button(control(Action::RemoveScene), {x + half + 6, buttons_y + button_h + 6, half, button_h},
           s.remove);

    const float top = r.y + 32;
    float area = buttons_y - 8 - top;
    const std::size_t count = s.rows.size();
    const float step = kSceneRowH + 3;
    auto per_page = static_cast<std::size_t>(std::max(1.0f, std::floor((area + 3) / step)));
    const bool paged = count > per_page;
    if (paged) {
      area -= kPagerH + 4;
      per_page = static_cast<std::size_t>(std::max(1.0f, std::floor((area + 3) / step)));
    }
    // Whole pages, except that the last one is filled from the end.
    const std::size_t first = paged ? std::min(s.anchor / per_page * per_page, count - per_page) : 0;
    const std::size_t last = std::min(count, first + per_page);
    float y = top;
    for (std::size_t i = first; i < last; ++i, y += step) {
      const auto& row = s.rows[i];
      const ControlId id = control(Action::SelectScene, row.id);
      const Rect box{x, y, w, kSceneRowH};
      fill(box, row.active ? kAccent : (hovered(id) ? kRaisedHover : kRaised.with_alpha(120)), 7);
      if (row.pending) stroke(box, kAccent, 1.5f, 7);
      text(row.name + (row.pending ? "\xE2\x80\xA6" : ""), {box.x + 10, box.y, box.w - 20, box.h},
           row.active ? kOnAccent : kText, kFont, row.active);
      if (focused(id)) focus_ring(box, 7);
      add_hit(id, box);
    }
    if (paged) {
      pager(Action::ScrollScenes, {x, buttons_y - 8 - kPagerH, w, kPagerH}, first, last,
            first >= per_page ? first - per_page : 0, count);
    }
  }

  void overlays_card(Rect r) {
    card(r, "OVERLAYS");
    const float x = r.x + kPad - 2;
    const float w = r.w - 2 * (kPad - 2);
    const auto& panel = v_.overlays;
    const float buttons_y = r.bottom() - 10 - 28;
    const float half = (w - 6) / 2;
    button(control(Action::AddTextOverlay), {x, buttons_y, half, 28}, panel.add_text);
    button(control(Action::AddImageOverlay), {x + half + 6, buttons_y, half, 28}, panel.add_image);

    const float top = r.y + 30;
    float area = buttons_y - 6 - top;
    const std::size_t count = panel.rows.size();
    if (count == 0) {
      paragraph(panel.empty_text, {x + 2, top, w - 4, area}, kTextDim, kSmall, 3);
      return;
    }
    const float row_h = 28, step = row_h + 3;
    const auto fit = [&](float room) {
      return static_cast<std::size_t>(std::max(1.0f, std::floor((room + 3) / step)));
    };
    auto per_page = fit(area);
    const bool paged = count > per_page;
    if (paged) {
      area -= kPagerH + 3;
      per_page = fit(area);
    }
    const std::size_t first = paged ? std::min(panel.anchor / per_page * per_page, count - per_page) : 0;
    const std::size_t last = std::min(count, first + per_page);
    float y = top;
    for (std::size_t i = first; i < last; ++i, y += step) {
      const auto& row = panel.rows[i];
      const ControlId name = control(Action::SelectOverlay, row.id);
      toggle(control(Action::ToggleOverlay, row.id), {x, y, 34, row_h}, row.toggle);
      const Rect box{x + 40, y, w - 40 - 56, row_h};
      fill(box, hovered(name) ? kRaisedHover : kRaised.with_alpha(row.selected ? 255 : 90), 7);
      if (row.selected) fill({box.x, box.y + 6, 3, box.h - 12}, kAccent, 1.5f);
      text(row.name, {box.x + 10, box.y, box.w - 14, box.h},
           row.toggle.active ? (row.selected ? kAccentText : kText) : kTextDim, kFont, row.selected);
      if (focused(name)) focus_ring(box, 7);
      add_hit(name, box);
      button(control(Action::EditOverlay, row.id), {x + w - 52, y, 52, row_h}, row.edit);
    }
    if (paged) {
      pager(Action::ScrollOverlays, {x, buttons_y - 6 - kPagerH, w, kPagerH}, first, last,
            first >= per_page ? first - per_page : 0, count);
    }
  }

  void overlay_editor(float W, float H) {
    const auto& e = *v_.overlay_editor;
    const bool is_text = e.kind == OverlayKind::Text;
    const Rect r = modal_panel(W, H, 480, is_text ? 360 : 236);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text(e.title, {x, r.y + 18, w, 26}, kText, 17, true);
    const float browse_w = e.browse ? 108 : 0;
    field(control(Action::FieldOverlay), {x, r.y + 52, w - browse_w, 52}, e.content);
    if (e.browse) {
      button(control(Action::BrowseImage), {x + w - 100, r.y + 70, 100, 32}, *e.browse);
    }
    float y = r.y + 112;
    if (is_text) {
      const auto row = [&](const char* title) {
        text(title, {x, y, w, 16}, kTextDim, kSmall);
        fill({x, y + 18, w, 34}, kWindow, 8);
      };
      row("Color");
      const float third = (w - 6) / static_cast<float>(kTextColors.size());
      for (std::size_t i = 0; i < kTextColors.size(); ++i) {
        const TextColor c = kTextColors[i];
        segment(control(Action::OverlayColor, static_cast<std::int64_t>(c)),
                {x + 3 + third * static_cast<float>(i), y + 21, third, 28},
                c == TextColor::White ? "White" : c == TextColor::Orange ? "Orange" : "Black",
                e.color == c);
      }
      y += 62;
      row("Background");
      const float half = (w - 6) / 2;
      segment(control(Action::OverlayBackdrop, 1), {x + 3, y + 21, half, 28}, "Plate", e.backdrop);
      segment(control(Action::OverlayBackdrop, 0), {x + 3 + half, y + 21, half, 28}, "None",
              !e.backdrop);
      y += 62;
    }
    paragraph(e.hint, {x, y, w, 2 * kLine}, kTextDim, kSmall, 2);

    const float by = r.bottom() - 18 - 34;
    button(control(Action::SaveOverlay), {r.right() - 20 - 100, by, 100, 34}, e.save, Style::Primary);
    button(control(Action::CancelOverlay), {r.right() - 20 - 100 - 10 - 100, by, 100, 34}, e.cancel);
    if (e.remove) button(control(Action::DeleteOverlay), {x, by, 100, 34}, *e.remove, Style::Danger);
  }

  void layers_card(Rect r) {
    card(r, "LAYERS");
    const float x = r.x + kPad - 2;
    const float w = r.w - 2 * (kPad - 2);
    const auto& panel = v_.layers;
    float y = r.y + 30;

    fill({x, y, w, 28}, kWindow, 8);
    const float half = (w - 4) / 2;
    for (std::size_t i = 0; i < kAllCanvases.size(); ++i) {
      const CanvasId c = kAllCanvases[i];
      segment(control(Action::EditCanvas, c),
              {x + 2 + half * static_cast<float>(i), y + 2, half, 24}, canvas_label(c),
              panel.canvas == c);
    }
    y += 36;

    // Top layer first, as they stack.
    for (const auto& row : panel.rows) {
      const ControlId name = control(Action::SelectLayer, row.slot);
      toggle(control(Action::ToggleLayer, row.slot), {x, y, 34, 30}, row.toggle);
      const Rect box{x + 40, y, w - 40 - 36, 30};
      fill(box, hovered(name) ? kRaisedHover : kRaised.with_alpha(row.selected ? 255 : 90), 7);
      if (row.selected) fill({box.x, box.y + 6, 3, box.h - 12}, kAccent, 1.5f);
      text(row.name, {box.x + 10, box.y, box.w - 14, box.h},
           row.toggle.active ? (row.selected ? kAccentText : kText) : kTextDim, kFont, row.selected);
      if (focused(name)) focus_ring(box, 7);
      add_hit(name, box);
      button(control(Action::SwapLayers, row.slot), {x + w - 30, y, 30, 30}, plain(row.swap));
      y += 34;
    }
    y += 4;
    text(panel.position, {x, y, w, 16}, kTextDim, kSmall);
    text(panel.size, {x, y + 16, w, 16}, kTextDim, kSmall);
    y += 36;
    button(control(Action::FillLayer), {x, y, w, 28}, panel.fill);
    y += 32;
    if (r.h >= kLayersH) {
      text("Drag on the preview", {x, y, w, 16}, kTextDisabled, kSmall);
      text("Arrows move, Shift resizes", {x, y + 15, w, 16}, kTextDisabled, kSmall);
    }
  }

  // The arrow buttons keep their glyph while pending instead of gaining "…".
  static Button plain(Button b) {
    if (b.pending) b.enabled = false;
    b.pending = false;
    return b;
  }

  void layout_bar(Rect r) {
    fill(r, kSurface, kRadius);
    const float seg_w = (r.w - 8) / 3.0f;
    for (std::size_t i = 0; i < v_.layouts.size(); ++i) {
      const auto& l = v_.layouts[i];
      segment(control(Action::SetLayout, l.layout),
              {r.x + 4 + seg_w * static_cast<float>(i), r.y + 4, seg_w, r.h - 8}, l.label,
              l.selected, l.pending);
    }
  }

  void preview_card(Rect r) {
    fill(r, kSurface, kRadius);
    const float caption_h = 30;
    const float area_top = r.y + 34;
    const float area_h = std::max(40.0f, r.bottom() - caption_h - kCanvasHitMargin - area_top);
    const float gap = 2 * kCanvasHitMargin + 6;
    const float inner_w = std::max(0.0f, r.w - 2 * (kCanvasHitMargin + 4));

    // The vertical canvas takes its height up to a share of the width; the
    // horizontal one takes the rest. Neither depends on which one is edited,
    // so selecting a canvas never moves it under the pointer.
    const float v_w = std::floor(std::min(area_h * 9.0f / 16.0f, inner_w * 0.3f));
    const float v_h = std::floor(v_w * 16.0f / 9.0f);
    const float h_w = std::floor(std::max(0.0f, std::min(inner_w - gap - v_w, area_h * 16.0f / 9.0f)));
    const float h_h = std::floor(h_w * 9.0f / 16.0f);
    const float x = r.x + std::floor((r.w - h_w - gap - v_w) / 2);
    const float y = area_top + std::floor((area_h - std::max(h_h, v_h)) / 2);

    frame_.preview = {x, y, h_w, h_h};
    frame_.vertical_preview = {x + h_w + gap, y, v_w, v_h};
    canvas(v_.canvases[0], frame_.preview, in_.preview_present);
    canvas(v_.canvases[1], frame_.vertical_preview, in_.vertical_preview_present);

    const Rect bottom{r.x + kPad, r.bottom() - caption_h, r.w - 2 * kPad, caption_h - 2};
    const auto& edited = v_.canvases[canvas_index(v_.layers.canvas)];
    if (v_.notice) {
      notice(bottom);
    } else if (edited.has_video) {
      text(edited.caption, bottom, kTextDim, kSmall);
    } else {
      const float title_w = std::min(tw(edited.empty_title, kSmall, true), bottom.w);
      text(edited.empty_title, {bottom.x, bottom.y, title_w + 1, bottom.h}, kText, kSmall, true);
      text(edited.empty_detail, {bottom.x + title_w + 10, bottom.y, bottom.w - title_w - 10, bottom.h},
           kTextDim, kSmall);
    }
  }

  void canvas(const CanvasView& c, Rect area, bool present) {
    // Title and the outputs that show this canvas.
    float right = area.right();
    for (auto it = c.uses.rbegin(); it != c.uses.rend(); ++it) {
      const float bw = tw(it->text, kSmall, true) + 26;
      badge(right, area.y - 26, *it, bw);
      right -= bw + 4;
    }
    text(c.title, {area.x, area.y - 26, right - area.x - 4, 20}, c.editing ? kAccentText : kTextDim,
         kSmall, true);

    fill(area, kPreviewBackdrop);
    const bool overlaid = std::any_of(c.overlays.begin(), c.overlays.end(),
                                      [](const OverlayView& o) { return o.visible; });
    const bool picture = present && (c.has_video || overlaid);
    if (picture) frame_.ops.push_back(PreviewSurface{area, static_cast<int>(canvas_index(c.id))});

    // Placeholders where a layer has no picture, so the composition can be
    // edited before (or without) frames.
    for (std::size_t i = 0; i < c.layers.size(); ++i) {
      const auto& layer = c.layers[i];
      if (!layer.visible || (picture && layer.source_active)) continue;
      const Rect box = layer_box(area, layer.rect);
      if (box.w < 1 || box.h < 1) continue;
      const Color tint = layer.slot == SourceSlot::Screen ? rgb(0x3584e4) : rgb(0xc061cb);
      // Over a picture, a fill would tint what is composed above this layer.
      if (!picture) fill(box, tint.with_alpha(layer.slot == SourceSlot::Screen ? 48 : 90));
      stroke(box, tint.with_alpha(200), 1);
      // A label hidden under the layer above is not drawn.
      if (i == 0 && c.layers[1].visible &&
          layer_box(area, c.layers[1].rect).contains(box.x + box.w / 2, box.y + box.h / 2)) {
        continue;
      }
      std::string note = layer.note;
      if (layer.source_active) {
        note = "Waiting for the first frame\xE2\x80\xA6";
        if (tw(note, kSmall) > box.w - 8) note = "Waiting\xE2\x80\xA6";
      }
      const float cy = box.y + box.h / 2;
      if (box.h >= 40 && box.w >= 48) {
        text(layer.name, {box.x + 4, cy - 17, box.w - 8, 17}, kText, kSmall, true, TextAlign::Center);
        text(note, {box.x + 4, cy, box.w - 8, 16}, kTextDim, kSmall, false, TextAlign::Center);
      } else if (box.h >= 16 && box.w >= 48) {
        text(layer.name, {box.x + 4, cy - 8, box.w - 8, 16}, kText, kSmall, true, TextAlign::Center);
      }
    }
    if (!c.layers[0].visible && !c.layers[1].visible) {
      text("Both layers hidden", {area.x + 4, area.y + area.h / 2 - 10, area.w - 8, 20}, kTextDim,
           kSmall, false, TextAlign::Center);
    }

    // The engine draws overlays into the picture; without one, show their boxes.
    if (!picture) {
      for (const auto& o : c.overlays) {
        const Rect box = layer_box(area, o.rect);
        if (!o.visible || box.w < 1 || box.h < 1) continue;
        fill(box, kRaised.with_alpha(220));
        if (box.h >= 12) text(o.name, {box.x + 3, box.y, box.w - 6, box.h}, kText, kSmall, false,
                              TextAlign::Center);
      }
    }

    stroke({area.x - 1, area.y - 1, area.w + 2, area.h + 2}, c.editing ? kAccent : kBorder, 1);

    // The box and corners of what is selected.
    for (const auto& layer : c.layers) {
      if (layer.selected) selection(area, layer.rect, layer.visible, layer.pending);
    }
    for (const auto& o : c.overlays) {
      if (o.selected) selection(area, o.rect, o.visible, o.pending);
    }

    const ControlId id = control(Action::Canvas, c.id);
    const Rect grown{area.x - kCanvasHitMargin, area.y - kCanvasHitMargin,
                     area.w + 2 * kCanvasHitMargin, area.h + 2 * kCanvasHitMargin};
    if (focused(id)) stroke(grown, kAccent, 2, 6);
    add_hit(id, grown);
  }

  void selection(Rect area, const LayerRect& rect, bool visible, bool pending) {
    const Rect box = layer_box(area, rect);
    if (box.w < 1 || box.h < 1) return;
    if (!visible) {
      stroke(box, kTextDim.with_alpha(150), 1);
      return;
    }
    const Color line = pending ? kAccentText : kAccent;
    stroke(box, line, 1.5f);
    const float h = kHandleSize;
    for (const float hx : {box.x, box.right()}) {
      for (const float hy : {box.y, box.bottom()}) {
        fill({hx - h / 2, hy - h / 2, h, h}, line, 2);
      }
    }
  }

  void notice(Rect r) {
    const Color c = tone_color(v_.notice->tone);
    fill(r, rgb(0x2a2420, 240), 8);
    stroke(r, c, 1.5f, 8);
    const Rect close{r.right() - 26, r.y + 2, 24, r.h - 4};
    text(v_.notice->text, {r.x + 10, r.y, r.w - 42, r.h}, kText, kSmall);
    const ControlId id = control(Action::DismissNotice);
    fill(close, hovered(id) ? kRaisedHover : kRaised, 6);
    text("\xC3\x97", close, kText, 16, true, TextAlign::Center);
    if (focused(id)) focus_ring(close, 6);
    add_hit(id, close);
  }

  void source_column(const SourceRow& s, Rect r) {
    text(s.title, {r.x, r.y, r.w, 16}, kTextDim, kSmall, true);
    badge(r.x + std::min(tw(s.status.text, kSmall, true) + 26, r.w), r.y + 18, s.status, r.w);
    text(s.name, {r.x, r.y + 42, r.w, 20}, kText, kFont, true);
    paragraph(s.detail, {r.x, r.y + 63, r.w, 2 * kLine}, tone_color(s.detail_tone), kSmall, 2);

    Button choose = s.choose;
    if (choose.label.rfind("Share", 0) == 0) choose.label = "Share\xE2\x80\xA6";
    Button remove = s.remove;
    const bool narrow = r.w < kNarrowColumn;
    if (narrow) {
      remove.label = "\xC3\x97";
      if (choose.label.rfind("Replace", 0) == 0) choose.label = "Change";
    }
    const float choose_w = narrow ? r.w - 34 : std::floor((r.w - 6) * 0.55f);
    const auto cid = control(Action::ChooseSource, s.slot);
    const Rect crect{r.x, r.y + 98, choose_w, 28};
    button(cid, crect, choose);
    rects_.push_back({cid, crect});
    button(control(Action::RemoveSource, s.slot), {r.x + choose_w + 6, r.y + 98, r.w - choose_w - 6, 28},
           remove);
  }

  void sources_card(Rect r) {
    card(r, "SOURCES AND AUDIO");
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    const float column = std::floor((w - 2 * kGap) / 3);
    source_column(v_.screen, {x, r.y + 30, column, 126});
    source_column(v_.camera, {x + column + kGap, r.y + 30, column, 126});
    source_column(v_.mic.device, {x + 2 * (column + kGap), r.y + 30, column, 126});
    audio_row({x, r.y + 164, w, 32}, "Mic gain", v_.mic, Action::MicGain, Action::ToggleMute);
    system_row({x, r.y + 202, w, 32});
  }

  // A volume slider with its level meter, value and mute. `label` is empty when
  // the caller put something else in its place.
  void audio_row(Rect r, const char* label, const AudioStripView& m, Action gain, Action mute) {
    fill({r.x, r.y - 5, r.w, 1}, kRaised);
    const float label_w = 70, mute_w = 78, val_w = 48;
    r.w -= kRowEnd;  // both rows leave room for the remove button
    text(label, {r.x, r.y + 2, label_w, 28}, kTextDim, kSmall, true);

    // Gain slider with the level meter under its track.
    const Rect slider{r.x + label_w + 4, r.y + 2, r.w - label_w - mute_w - val_w - 24, 28};
    const ControlId gid = control(gain);
    const float track_y = slider.y + 8;
    fill({slider.x, track_y, slider.w, 6}, kRaised, 3);
    const float frac = std::clamp(m.gain / m.gain_max, 0.0f, 1.0f);
    fill({slider.x, track_y, slider.w * frac, 6}, m.gain_pending ? kAccentText : kAccent, 3);
    fill({slider.x + slider.w / m.gain_max - 0.5f, track_y - 3, 1, 12}, kTextDim);  // 100% tick
    fill({slider.x + slider.w * frac - 7, track_y - 4, 14, 14}, kText, 7);

    const Rect meter{slider.x, slider.y + 21, slider.w, 5};
    fill(meter, kRaised, 2.5f);
    if (m.level && m.meter_live) {
      const float full = meter.w * *m.level;
      const float t1 = meter.w * 0.7f, t2 = meter.w * 0.9f;
      fill({meter.x, meter.y, std::min(full, t1), meter.h}, kGood, 2.5f);
      if (full > t1) fill({meter.x + t1, meter.y, std::min(full, t2) - t1, meter.h}, kWarn);
      if (full > t2) fill({meter.x + t2, meter.y, full - t2, meter.h}, kBad);
    }
    const Rect grab{slider.x - 8, slider.y, slider.w + 16, slider.h};
    if (focused(gid)) focus_ring(grab, 8);
    // The hit's width is the track's, so a click maps to the gain under it.
    add_hit(gid, {slider.x, slider.y, slider.w, slider.h});

    text(m.gain_text, {slider.right() + 8, r.y + 2, val_w, 28}, m.gain_pending ? kAccentText : kText,
         kFont, true, TextAlign::Right);
    button(control(mute), {r.right() - mute_w, r.y + 2, mute_w, 28}, m.mute);
  }

  // The system audio is off until asked for: then its row is a volume like the
  // microphone's, with the output in place of the label.
  void system_row(Rect r) {
    const auto& m = v_.system_audio;
    const auto choose = control(Action::ChooseSource, SourceSlot::SystemAudio);
    const auto remove = control(Action::RemoveSource, SourceSlot::SystemAudio);
    Button pick = m.device.choose;
    if (m.device.active) {
      audio_row(r, "", m, Action::SystemGain, Action::ToggleSystemMute);
      pick.label = "System";
      const Rect box{r.x, r.y + 4, 64, 24};
      button(choose, box, pick);
      rects_.push_back({choose, box});
    } else {
      fill({r.x, r.y - 5, r.w, 1}, kRaised);
      text("System", {r.x, r.y + 2, 70, 28}, kTextDim, kSmall, true);
      pick.label = "Capture\xE2\x80\xA6";
      const Rect box{r.x + 74, r.y + 2, 96, 28};
      button(choose, box, pick);
      rects_.push_back({choose, box});
      const bool failed = !m.device.detail.empty();
      text(failed ? m.device.detail : "Not captured",
           {box.right() + 10, r.y + 2, r.right() - box.right() - 10 - kRowEnd, 28},
           failed ? tone_color(m.device.detail_tone) : kTextDim, kSmall);
    }
    if (m.device.remove.enabled) {
      Button off = m.device.remove;
      off.label = "\xC3\x97";
      button(remove, {r.right() - 28, r.y + 2, 28, 28}, plain(off));
    }
  }

  void video_card(Rect r) {
    card(r, "");
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    text("Video", {x, r.y + 10, 100, 22}, kText, 15, true);
    text(v_.video.summary, {x, r.y + 36, w, 18}, kTextDim, kSmall);
    button(control(Action::OpenVideo), {x + w - 92, r.y + 7, 92, 26}, v_.video.change);
  }

  void video_dialog(float W, float H) {
    const auto& d = *v_.video_dialog;
    const Rect r = modal_panel(W, H, 480, 340);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text("Video settings", {x, r.y + 18, w, 26}, kText, 17, true);

    float y = r.y + 54;
    const auto row = [&](const char* title, std::size_t count, auto&& each) {
      text(title, {x, y, w, 16}, kTextDim, kSmall);
      fill({x, y + 18, w, 34}, kWindow, 8);
      const float step = (w - 6) / static_cast<float>(count);
      for (std::size_t i = 0; i < count; ++i) {
        each(i, Rect{x + 3 + step * static_cast<float>(i), y + 21, step, 28});
      }
      y += 62;
    };
    const auto choice = [&](ControlId id, Rect box, const std::string& label, bool selected) {
      segment(id, box, label, selected);
      if (d.locked) frame_.hits.pop_back();  // shown, but nothing to press
    };
    row("Resolution", kResolutions.size(), [&](std::size_t i, Rect box) {
      const Resolution value = kResolutions[i];
      choice(control(Action::VideoResolution, static_cast<std::int64_t>(value)), box,
             std::string(to_string(value)), d.settings.resolution == value);
    });
    row("Frames per second", kFrameRates.size(), [&](std::size_t i, Rect box) {
      const auto fps = kFrameRates[i];
      choice(control(Action::VideoFrameRate, fps), box, std::to_string(fps),
             d.settings.fps == fps);
    });
    row("Video bitrate (Mbps)", kBitratesKbps.size(), [&](std::size_t i, Rect box) {
      const auto kbps = kBitratesKbps[i];
      std::string label = kbps == 0 ? "Auto" : std::to_string(kbps / 1000);
      if (kbps % 1000 != 0) label += "." + std::to_string(kbps % 1000 / 100);
      choice(control(Action::VideoBitrate, kbps), box, label, d.settings.bitrate_kbps == kbps);
    });
    paragraph(d.hint, {x, y, w, 2 * kLine + 2}, d.locked ? kWarn : kTextDim, kSmall, 2);

    button(control(Action::CloseVideo), {r.right() - 20 - 100, r.bottom() - 18 - 34, 100, 34},
           d.done, Style::Primary);
  }

  // Returns the height used, which depends on what there is to say.
  float recording_card(Rect r) {
    const auto& o = v_.recording;
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    float lines = 0;
    if (!o.detail.empty()) {
      lines = kLine * static_cast<float>(wrap(width_fn(kSmall, false), o.detail, w, 4).size());
    } else if (!o.hint.empty()) {
      lines = 18;
    }
    const float h = 138 + lines + (o.show_open_folder ? 36 : 0) + 8;
    card({r.x, r.y, r.w, h}, "");

    float y = r.y + 10;
    text(o.title, {x, y, 100, 22}, kText, 15, true);
    const float bw = tw(o.status.text, kSmall, true) + 26;
    badge(x + w, y + 1, o.status, w * 0.6f);
    if (!o.elapsed.empty()) {
      text(o.elapsed, {x + 100, y, w - 100 - bw - 8, 22}, kText, 15, true, TextAlign::Right);
    }
    y += 28;
    const float browse_width = o.choose_folder ? 100 : 0;
    field(control(Action::EditLocation), {x, y, w - browse_width, 52}, v_.location);
    if (o.choose_folder) {
      button(control(Action::ChooseRecordingFolder), {x + w - 92, y + 18, 92, 32}, *o.choose_folder);
    }
    y += 58;
    button(control(Action::ToggleRecording), {x, y, w - (o.recover ? 104 : 0), 36}, o.action,
           o.action.active || o.action.label.rfind("Stop", 0) == 0 ? Style::Danger : Style::Primary);
    if (o.recover) button(control(Action::RecoverRecording), {x + w - 96, y, 96, 36}, *o.recover);
    y += 42;
    if (!o.detail.empty()) {
      paragraph(o.detail, {x, y, w, lines}, tone_color(o.detail_tone), kSmall, 4);
    } else if (!o.hint.empty()) {
      text(o.hint, {x, y, w, 18}, kTextDim, kSmall);
    }
    if (o.show_open_folder) {
      button(control(Action::OpenFolder), {x, y + lines + 6, 130, 28}, o.open_folder);
    }
    return h;
  }

  float destination_height(const DestinationRow& row, float inner_w) const {
    if (row.detail.empty()) return kDestinationRowH;
    return kDestinationRowH +
           kLine * static_cast<float>(wrap(width_fn(kSmall, false), row.detail, inner_w, 2).size());
  }

  void broadcast_card(Rect r) {
    card(r, "");
    const auto& b = v_.broadcast;
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    text("Broadcast", {x, r.y + 10, 110, 22}, kText, 15, true);
    badge(x + w, r.y + 11, b.status, w - 110);

    float bottom = r.bottom() - 10 - 36;
    button(control(Action::ToggleBroadcast), {x, bottom, w, 36}, b.action,
           b.action.active ? Style::Danger : Style::Primary);
    if (!b.hint.empty()) {
      bottom -= 20;
      text(b.hint, {x, bottom, w, 18}, kTextDim, kSmall);
    }
    bottom -= 36;
    float top = r.y + 40;
    if (v_.chat) {
      fill({x, top - 2, w, 28}, kWindow, 8);
      const float half = (w - 4) / 2;
      segment(control(Action::BroadcastTab, std::int64_t{0}), {x + 2, top, half, 24},
              "Destinations", !v_.chat->open);
      segment(control(Action::BroadcastTab, std::int64_t{1}), {x + 2 + half, top, half, 24}, "Chat",
              v_.chat->open);
      top += 34;
      if (v_.chat->open) {
        button(control(Action::OpenAccounts), {x, bottom, w, 30}, v_.chat->manage);
        chat({x, top, w, std::max(0.0f, bottom - 8 - top)});
        return;
      }
    }
    button(control(Action::AddDestination), {x, bottom, w, 30}, b.add);

    float area = bottom - 8 - top;
    if (b.rows.empty()) {
      paragraph(b.empty_text, {x, top, w, std::max(0.0f, area)}, kTextDim, kSmall, 4);
      return;
    }

    // Rows differ in height, so pages are filled greedily from the top.
    const float inner_w = w - 16;
    const auto page_end = [&](std::size_t first, float room) {
      std::size_t end = first;
      float used = 0;
      while (end < b.rows.size()) {
        const float h = destination_height(b.rows[end], inner_w) + (end > first ? 4.0f : 0.0f);
        if (used + h > room && end > first) break;
        used += h;
        ++end;
      }
      return end;
    };
    const bool paged = page_end(0, area) < b.rows.size();
    if (paged) area -= kPagerH + 4;
    std::size_t first = 0, previous = 0;
    std::size_t last = page_end(0, area);
    while (b.anchor >= last && last < b.rows.size()) {
      previous = first;
      first = last;
      last = page_end(first, area);
    }
    float y = top;
    for (std::size_t i = first; i < last; ++i) {
      const float h = destination_height(b.rows[i], inner_w);
      destination_row(b.rows[i], {x, y, w, h});
      y += h + 4;
    }
    if (paged) {
      pager(Action::ScrollDestinations, {x, bottom - 8 - kPagerH, w, kPagerH}, first, last, previous,
            b.rows.size());
    }
  }

  // Which chats are read, then the newest messages at the bottom.
  void chat(Rect r) {
    const auto& c = *v_.chat;
    float y = r.y;
    for (const auto& row : c.accounts) {
      if (y + 22 > r.bottom()) return;
      toggle(control(Action::ToggleChat, row.platform), {r.x, y, 34, 22}, row.toggle);
      text(platform_name(row.platform), {r.x + 42, y, 64, 22}, kText, kSmall, true);
      text(row.note, {r.x + 108, y, r.w - 108, 22}, tone_color(row.tone), kSmall);
      y += 26;
    }
    fill({r.x, y + 2, r.w, 1}, kRaised);
    y += 8;
    const float room = r.bottom() - y;
    if (room < kLine) return;
    if (c.lines.empty()) {
      paragraph(c.empty_text, {r.x, y, r.w, room}, kTextDim, kSmall, 3);
      return;
    }
    // Measure from the newest back until the area is full.
    struct Block {
      const ChatLine* line;
      std::vector<std::string> rows;
      float height;
    };
    std::vector<Block> blocks;
    float used = 0;
    for (auto it = c.lines.rbegin(); it != c.lines.rend(); ++it) {
      auto rows = wrap(width_fn(kSmall, false), it->text, r.w - 10, 4);
      const float h = kLine * static_cast<float>(rows.size() + 1) + 4;
      if (used + h > room) break;
      used += h;
      blocks.push_back({&*it, std::move(rows), h});
    }
    float line_y = r.bottom() - used;
    for (auto it = blocks.rbegin(); it != blocks.rend(); ++it) {
      const ChatLine& line = *it->line;
      // A mark in the platform's color tells the two chats apart.
      fill({r.x, line_y + 2, 3, it->height - 8},
           line.platform == Platform::Twitch ? rgb(0x9146ff) : rgb(0xff4d4d), 1.5f);
      text(line.author, {r.x + 10, line_y, r.w - 10, kLine}, line.highlighted ? kAccentText : kTextDim,
           kSmall, true);
      float ty = line_y + kLine;
      for (const auto& row : it->rows) {
        text(row, {r.x + 10, ty, r.w - 10, kLine}, kText, kSmall);
        ty += kLine;
      }
      line_y += it->height;
    }
  }

  void accounts_dialog(float W, float H) {
    const auto& d = *v_.accounts_dialog;
    const Rect r = modal_panel(W, H, 480, 420);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text("Accounts and title", {x, r.y + 18, w, 26}, kText, 17, true);
    fill({x, r.y + 52, w, 34}, kWindow, 8);
    const float half = (w - 6) / 2;
    for (const auto p : kPlatforms) {
      segment(control(Action::AccountsPlatform, p),
              {x + 3 + half * static_cast<float>(platform_index(p)), r.y + 55, half, 28},
              platform_name(p), d.platform == p);
    }
    text(d.status, {x, r.y + 96, w, 18}, tone_color(d.status_tone), kSmall, true);
    float y = r.y + 120;
    const auto add_field = [&](Action action, const std::optional<FieldView>& f) {
      if (!f) return;
      field(control(action), {x, y, w, 52}, *f);
      y += 60;
    };
    add_field(Action::FieldClientId, d.client_id);
    add_field(Action::FieldClientSecret, d.client_secret);
    add_field(Action::FieldStreamTitle, d.title);
    add_field(Action::FieldStreamCategory, d.category);
    if (d.visibility) {
      text("Who can watch", {x, y, w, 18}, kText, kSmall);
      fill({x, y + 20, w, 34}, kWindow, 8);
      const float third = (w - 6) / 3;
      for (const auto who : kVisibilities) {
        segment(control(Action::ChooseVisibility, static_cast<std::int64_t>(who)),
                {x + 3 + third * static_cast<float>(who), y + 23, third, 28},
                visibility_name(who), *d.visibility == who);
      }
      y += 62;
    }
    if (d.add_destination) {
      button(control(Action::AddAccountDestination), {x, y, w, 30}, *d.add_destination);
      y += 36;
    }
    if (!d.code.empty()) {
      text(d.url, {x, y, w, 20}, kText, kFont);
      fill({x, y + 26, w, 52}, kWindow, 8);
      text(d.code, {x, y + 26, w, 52}, kAccentText, 24, true, TextAlign::Center);
      y += 86;
    }
    paragraph(d.hint, {x, y, w, 3 * kLine + 4}, tone_color(d.hint_tone), kSmall, 3);

    const float by = r.bottom() - 18 - 34;
    float right = r.right() - 20;
    if (d.primary) {
      const float pw = std::max(120.0f, tw(d.primary->label, kFont, true) + 32);
      button(control(d.primary_action), {right - pw, by, pw, 34}, *d.primary, Style::Primary);
      right -= pw + 10;
    }
    button(control(Action::CloseAccounts), {right - 100, by, 100, 34}, d.close);
    if (d.secondary) button(control(d.secondary_action), {x, by, 110, 34}, *d.secondary);
  }

  void destination_row(const DestinationRow& row, Rect r) {
    fill(r, kRaised.with_alpha(110), 8);
    const float x = r.x + 8;
    const float w = r.w - 16;

    toggle(control(Action::ToggleDestination, row.id), {x, r.y + 4, 34, 22}, row.toggle);
    const float status_w = std::min(tw(row.status.text, kSmall, true) + 26, w * 0.55f);
    badge(x + w, r.y + 5, row.status, w * 0.55f);
    text(row.name, {x + 42, r.y + 4, w - 42 - status_w - 6, 22}, kText, kFont, true);

    float right = x + w;
    const float by = r.y + 28;
    button(control(Action::EditDestination, row.id), {right - 52, by, 52, 20}, row.edit);
    right -= 58;
    if (row.retry) {
      button(control(Action::RetryDestination, row.id), {right - 56, by, 56, 20}, plain(*row.retry));
      right -= 62;
    }
    const float elapsed_w = row.elapsed.empty() ? 0 : tw(row.elapsed, kSmall, true) + 6;
    text(row.target, {x, by, right - x - elapsed_w, 20}, kTextDim, kSmall);
    text(row.elapsed, {right - elapsed_w, by, elapsed_w, 20}, kText, kSmall, true);

    if (!row.detail.empty()) {
      paragraph(row.detail, {x, r.y + 50, w, r.h - 50}, tone_color(row.detail_tone), kSmall, 2);
    }
  }

  void status_bar(Rect r) {
    fill(r, kSurface);
    const Color c = tone_color(v_.session.tone);
    fill({r.x + kMargin, r.y + 10, 8, 8}, c, 4);
    text(v_.session.text, {r.x + kMargin + 16, r.y, r.w / 2, r.h}, c, kSmall, true);
    // The figures keep their room; the scene and notes take what is left.
    float right = r.right() - kMargin;
    if (!v_.usage.empty()) {
      const float w = tw(v_.usage, kSmall);
      text(v_.usage, {right - w, r.y, w, r.h}, kTextDim, kSmall, false, TextAlign::Right);
      right -= w + 3 * kGap;
    }
    const float left = r.x + kMargin + 16 + tw(v_.session.text, kSmall, true) + kGap;
    text(v_.session_detail, {left, r.y, right - left, r.h}, kTextDim, kSmall, false, TextAlign::Right);
  }

  // ---- overlays ----

  void menu() {
    const auto& m = *v_.menu;
    const ControlId owner = control(Action::ChooseSource, m.slot);
    Rect anchor{kMargin, in_.size.h / 2, 120, 28};
    for (const auto& h : rects_) {
      if (h.id == owner) anchor = h.rect;
    }
    const float item_h = 32;
    const std::size_t rows = m.items.size() + 1;
    const float w = 300;
    const float h = 34 + item_h * static_cast<float>(rows) + (m.items.empty() ? 28 : 0) + 8;
    float x = std::clamp(anchor.right() - w, kMargin, std::max(kMargin, in_.size.w - w - kMargin));
    float y = anchor.y - 6 - h;
    if (y < kMargin) y = std::min(anchor.bottom() + 6, std::max(kMargin, in_.size.h - h - kMargin));
    const Rect r{x, y, w, h};

    frame_.hits.clear();  // modal: only the menu takes input
    fill({r.x - 1, r.y - 1, r.w + 2, r.h + 2}, kBorder, kRadius + 1);
    fill(r, kRaised, kRadius);
    text(m.title, {r.x + kPad, r.y + 6, r.w - 2 * kPad, 24}, kTextDim, kSmall, true);
    float iy = r.y + 34;
    if (m.items.empty()) {
      text(m.empty_text, {r.x + kPad, iy, r.w - 2 * kPad, 24}, kTextDim, kFont);
      iy += 28;
    }
    for (std::size_t i = 0; i < m.items.size(); ++i) {
      item(control(Action::PickMenuItem, static_cast<std::int64_t>(i)), {r.x + 6, iy, r.w - 12, item_h - 2},
           (m.items[i].current ? "\xE2\x80\xA2 " : "") + m.items[i].label, m.items[i].current);
      iy += item_h;
    }
    item(control(Action::PickMenuItem, static_cast<std::int64_t>(m.items.size())),
         {r.x + 6, iy, r.w - 12, item_h - 2}, m.refresh_label, false);
  }

  void item(ControlId id, Rect r, const std::string& label, bool current) {
    if (hovered(id) || focused(id)) fill(r, kRaisedHover, 6);
    text(label, {r.x + 10, r.y, r.w - 20, r.h}, current ? kAccentText : kText, kFont);
    if (focused(id)) stroke(r, kAccent, 2, 6);
    add_hit(id, r);
  }

  // Dims the studio and returns a centered panel that takes all input.
  Rect modal_panel(float W, float H, float want_w, float h) {
    frame_.hits.clear();
    fill({0, 0, W, H}, {0, 0, 0, 170});
    const float w = std::min(want_w, W - 2 * kMargin);
    const Rect r{std::floor((W - w) / 2), std::floor((H - h) / 2), w, h};
    fill({r.x - 1, r.y - 1, r.w + 2, r.h + 2}, kBorder, kRadius + 1);
    fill(r, kSurface, kRadius);
    return r;
  }

  void prompt(float W, float H) {
    const auto& p = *v_.prompt;
    const float body_h = p.body.empty() ? 0 : 44;
    const float field_h = p.field ? 64 : 0;
    const Rect r = modal_panel(W, H, 440, 54 + body_h + field_h + 62);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text(p.title, {x, r.y + 18, w, 26}, kText, 17, true);
    float y = r.y + 52;
    if (!p.body.empty()) {
      paragraph(p.body, {x, y, w, 36}, kTextDim, kFont, 2);
      y += body_h;
    }
    if (p.field) field(control(Action::FieldSceneName), {x, y, w, 52}, *p.field);
    const float by = r.bottom() - 18 - 34;
    button(control(Action::ConfirmPrompt), {r.right() - 20 - 120, by, 120, 34}, p.confirm,
           p.destructive ? Style::Danger : Style::Primary);
    button(control(Action::CancelPrompt), {r.right() - 20 - 120 - 10 - 110, by, 110, 34}, p.cancel);
  }

  void editor(float W, float H) {
    const auto& e = *v_.editor;
    const Rect r = modal_panel(W, H, 480, 462);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text(e.title, {x, r.y + 18, w, 26}, kText, 17, true);
    fill({x, r.y + 52, w, 34}, kWindow, 8);
    const float each = (w - 6) / static_cast<float>(kStreamServices.size());
    for (std::size_t i = 0; i < kStreamServices.size(); ++i) {
      segment(control(Action::DestinationService, static_cast<std::int64_t>(i)),
              {x + 3 + each * static_cast<float>(i), r.y + 55, each, 28}, kStreamServices[i].name,
              e.service == i);
    }
    field(control(Action::FieldDestinationName), {x, r.y + 98, w, 52}, e.name);
    field(control(Action::FieldEndpoint), {x, r.y + 158, w, 52}, e.endpoint);
    field(control(Action::FieldKey), {x, r.y + 218, w, 52}, e.key);

    text("Canvas", {x, r.y + 278, w, 16}, kTextDim, kSmall);
    fill({x, r.y + 296, w, 34}, kWindow, 8);
    const float half = (w - 6) / 2;
    for (std::size_t i = 0; i < kAllCanvases.size(); ++i) {
      const CanvasId c = kAllCanvases[i];
      segment(control(Action::DestinationCanvas, c),
              {x + 3 + half * static_cast<float>(i), r.y + 299, half, 28},
              canvas_label(c) + " " + e.canvas_sizes[canvas_index(c)], e.canvas == c);
    }
    paragraph(e.hint, {x, r.y + 342, w, 2 * kLine}, kTextDim, kSmall, 2);

    const float by = r.bottom() - 18 - 34;
    button(control(Action::SaveDestination), {r.right() - 20 - 100, by, 100, 34}, e.save, Style::Primary);
    button(control(Action::CancelDestination), {r.right() - 20 - 100 - 10 - 100, by, 100, 34}, e.cancel);
    if (e.remove) button(control(Action::DeleteDestination), {x, by, 100, 34}, *e.remove, Style::Danger);
  }

  void preflight(float W, float H) {
    const auto& p = *v_.preflight;
    const float want = 480;
    const float inner = std::min(want, W - 2 * kMargin) - 40 - 16;
    std::vector<float> heights;
    float body = 0;
    for (const auto& warning : p.warnings) {
      const auto lines = wrap(width_fn(kFont, false), warning, inner, 3).size();
      heights.push_back(kLine * static_cast<float>(lines) + 4);
      body += heights.back() + 8;
    }
    const Rect r = modal_panel(W, H, want, 54 + body + 66);
    text(p.title, {r.x + 20, r.y + 18, r.w - 40, 26}, kText, 17, true);
    float y = r.y + 54;
    for (std::size_t i = 0; i < p.warnings.size(); ++i) {
      fill({r.x + 20, y + 6, 6, 6}, kWarn, 3);
      paragraph(p.warnings[i], {r.x + 36, y, inner, heights[i]}, kText, kFont, 3);
      y += heights[i] + 8;
    }
    const float by = r.bottom() - 20 - 36;
    button(control(Action::ConfirmGoLive), {r.right() - 20 - 160, by, 160, 36}, p.confirm,
           Style::Primary);
    button(control(Action::CancelGoLive), {r.right() - 20 - 160 - 10 - 110, by, 110, 36}, p.cancel);
  }

  void dialog(float W, float H) {
    const auto& d = *v_.dialog;
    const Rect r = modal_panel(W, H, 480, 210);
    text(d.title, {r.x + 20, r.y + 18, r.w - 40, 26}, kText, 17, true);
    paragraph(d.body, {r.x + 20, r.y + 54, r.w - 40, 76}, kTextDim, kFont, 3);
    const float by = r.bottom() - 20 - 36;
    Button keep = d.keep_open;
    Button stop = d.stop_and_close;
    stop.label = d.waiting ? "Stopping\xE2\x80\xA6" : stop.label;
    button(control(Action::StopOutputsAndClose), {r.right() - 20 - 160, by, 160, 36}, stop, Style::Danger);
    button(control(Action::KeepOpen), {r.right() - 20 - 160 - 10 - 170, by, 170, 36}, keep);
  }

  const FrameInputs& in_;
  const StudioView& v_;
  Frame frame_;
  std::vector<Hit> rects_;  // control rects by id, for anchoring overlays
};

}  // namespace

Frame build_frame(const FrameInputs& in) { return Builder(in).build(); }

}  // namespace obsunix::ui
