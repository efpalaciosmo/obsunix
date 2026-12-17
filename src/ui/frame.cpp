#include "frame.hpp"

#include <algorithm>
#include <cmath>

#include "layers.hpp"
#include "theme.hpp"

namespace obsunix::ui {
namespace {

constexpr float kMargin = 12;
constexpr float kGap = 10;
constexpr float kPad = 12;
constexpr float kRadius = 10;
constexpr float kToolbarH = 48;
constexpr float kSceneRowH = 32;
constexpr float kDestinationRowH = 42;
constexpr float kPagerH = 24;
constexpr float kFont = 13;
constexpr float kSmall = 12;
constexpr float kLine = 16;  // of a kSmall paragraph

class Builder {
 public:
  explicit Builder(const FrameInputs& in) : in_(in), v_(in.view), colors_(in.palette) {}

  Frame build() {
    const float W = std::max(in_.size.w, 1.0f);
    const float H = std::max(in_.size.h, 1.0f);
    fill({0, 0, W, H}, colors_.window);

    if (v_.workspace.fullscreen) {
      fullscreen(W, H);
      return std::move(frame_);
    }
    toolbar(W);
    const float dock_h = v_.workspace.dock.height(H - kStatusH);
    const float top = H - kStatusH - dock_h;
    preview_card({0, kToolbarH, W, top - kToolbarH});
    if (dock_h > 0) dock({0, top, W, dock_h});
    if (v_.workspace.dragging_source) {
      help_ = v_.workspace.can_drop ? "Release to change the layer order" : "Drop on the other source · Esc to cancel";
    }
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
    } else if (v_.workspace.panels_open) {
      panel_menu(W);
    } else if (in_.show_tooltip && in_.hover && !help_.empty()) {
      tooltip(W, H);
    }
    return std::move(frame_);
  }

 private:
  Color tone_color(Tone t) const {
    switch (t) {
      case Tone::Neutral: return colors_.dim;
      case Tone::Accent: return colors_.accent_text;
      case Tone::Good: return colors_.good;
      case Tone::Warn: return colors_.warn;
      case Tone::Bad: return colors_.bad;
    }
    return colors_.dim;
  }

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
    stroke({r.x - 2, r.y - 2, r.w + 4, r.h + 4}, colors_.focus, 2, radius + 2);
  }

  void heading(Rect r, const std::string& label) {
    text(label, {r.x + 3, r.y, r.w - 3, 28}, colors_.dim, 11, true);
  }

  // Keep small controls legible with the same shapes on the CPU and GPU.
  enum class Icon { Screen, Phone, Camera, Eye, Copy, Trash, Settings, Record, Signal, Expand, Panels };
  void icon(Icon kind, Rect r, Color c) {
    const float x = std::floor(r.x + r.w / 2) - 8;
    const float y = std::floor(r.y + r.h / 2) - 8;
    switch (kind) {
      case Icon::Expand:
        for (float dx : {0.0f, 14.5f}) {
          for (float dy : {0.0f, 14.5f}) {
            fill({x + dx, y + (dy == 0 ? 0 : 10), 1.5f, 6}, c, 1);
            fill({x + (dx == 0 ? 0 : 10), y + dy, 6, 1.5f}, c, 1);
          }
        }
        break;
      case Icon::Panels:
        stroke({x, y + 1, 16, 14}, c, 1.4f, 2);
        fill({x, y + 8, 16, 1.4f}, c);
        fill({x + 5, y + 9, 1.4f, 5}, c);
        fill({x + 10, y + 9, 1.4f, 5}, c);
        break;
      case Icon::Screen:
        stroke({x, y + 1, 16, 11}, c, 1.4f, 2);
        fill({x + 7, y + 12, 2, 2}, c);
        fill({x + 4, y + 14, 8, 1.4f}, c, 1);
        break;
      case Icon::Phone:
        stroke({x + 3, y, 10, 16}, c, 1.4f, 2);
        fill({x + 7, y + 12, 2, 2}, c, 1);
        break;
      case Icon::Camera:
        stroke({x, y + 3, 16, 12}, c, 1.4f, 3);
        fill({x + 5, y + 1, 6, 3}, c, 1);
        stroke({x + 5, y + 6, 6, 6}, c, 1.3f, 3);
        break;
      case Icon::Eye:
        stroke({x, y + 3, 16, 10}, c, 1.4f, 5);
        fill({x + 5.5f, y + 5.5f, 5, 5}, c, 2.5f);
        break;
      case Icon::Copy:
        stroke({x + 5, y + 5, 10, 10}, c, 1.4f, 2);
        fill({x + 1, y + 1, 10, 1.5f}, c, 1);
        fill({x + 1, y + 1, 1.5f, 10}, c, 1);
        break;
      case Icon::Trash:
        stroke({x + 3, y + 5, 10, 10}, c, 1.4f, 2);
        fill({x + 1, y + 2, 14, 1.5f}, c, 1);
        fill({x + 6, y, 4, 2}, c, 1);
        break;
      case Icon::Settings:
        for (int i = 0; i < 3; ++i) {
          const float cy = y + 3 + 5 * static_cast<float>(i);
          fill({x + 1, cy - 0.7f, 14, 1.4f}, c, 1);
          fill({x + (i == 1 ? 9 : 3), cy - 2, 4, 4}, c, 2);
        }
        break;
      case Icon::Record:
        stroke({x, y, 16, 16}, c, 1.5f, 8);
        fill({x + 4, y + 4, 8, 8}, c, 4);
        break;
      case Icon::Signal:
        for (int i = -2; i <= 2; ++i) {
          const float h = 16 - 5 * static_cast<float>(std::abs(i));
          fill({x + 7 + 3.5f * static_cast<float>(i), y + 8 - h / 2, 2, h}, c, 1);
        }
        break;
    }
  }

  // Draw in logical pixels so these marks scale with the rest of the shell.
  void service_icon(ServiceIcon service, float x, float y) {
    const Color white = rgb(0xffffff);
    switch (service) {
      case ServiceIcon::YouTube:
        fill({x, y + 3, 20, 14}, rgb(0xff0033), 4);
        for (float dx = 0; dx < 6; ++dx) {
          fill({x + 8 + dx, y + 6 + dx * 0.6f, 1, 8 - dx * 1.2f}, white);
        }
        break;
      case ServiceIcon::Twitch: {
        const Color purple = rgb(0x9146ff);
        fill({x + 1, y + 2, 17, 14}, purple, 1);
        fill({x + 4, y, 16, 13}, purple);
        fill({x + 5, y + 2, 13, 10}, white);
        fill({x + 9, y + 4, 2, 5}, purple);
        fill({x + 13, y + 4, 2, 5}, purple);
        for (float dx = 0; dx < 5; ++dx) fill({x + 5 + dx, y + 15, 1, 5 - dx}, purple);
        break;
      }
      case ServiceIcon::Facebook:
        fill({x, y, 20, 20}, rgb(0x1877f2), 10);
        text("f", {x, y + 1, 20, 20}, white, 18, true, TextAlign::Center);
        break;
      case ServiceIcon::TikTok: {
        const auto note = [&](float dx, float dy, Color color) {
          stroke({x + dx + 2, y + dy + 9, 10, 10}, color, 3, 5);
          fill({x + dx + 9, y + dy + 1, 3, 13}, color);
          fill({x + dx + 11, y + dy + 2, 3, 4}, color, 1);
          fill({x + dx + 13, y + dy + 4, 5, 3}, color, 1);
        };
        note(-1, -1, rgb(0x25f4ee));
        note(1, 1, rgb(0xfe2c55));
        note(0, 0, colors_.text);
        break;
      }
      case ServiceIcon::Kick: {
        const auto green = rgb(0x53fc18);
        fill({x + 1, y + 1, 6, 18}, green);
        fill({x + 7, y + 7, 6, 6}, green);
        for (float dy : {1.0f, 13.0f}) {
          fill({x + 13, y + dy, 6, 6}, green);
          fill({x + 10, y + dy + (dy == 1 ? 3 : -3), 6, 6}, green);
        }
        break;
      }
      case ServiceIcon::Instagram:
        stroke({x + 1, y + 1, 18, 18}, rgb(0xf04586), 2, 5);
        stroke({x + 5, y + 5, 10, 10}, rgb(0xff8064), 2, 5);
        fill({x + 14, y + 4, 2, 2}, rgb(0xf98acf), 1);
        break;
      case ServiceIcon::Custom:
        icon(Icon::Signal, {x, y, 20, 20}, colors_.dim);
        break;
    }
  }

  void hint(ControlId id, const std::string& label) {
    if (hovered(id) || (!in_.hover && focused(id))) help_ = label;
  }

  void tool(ControlId id, Rect r, const Button& b, std::variant<Icon, const char*> symbol) {
    if (hovered(id) && b.enabled) fill(r, colors_.hover, 5);
    const Color c = !b.enabled ? colors_.disabled : hovered(id) ? colors_.text : colors_.dim;
    if (const auto* shape = std::get_if<Icon>(&symbol)) icon(*shape, r, c);
    else text(std::get<const char*>(symbol), r, c, 17, false, TextAlign::Center);
    if (b.pending) stroke(r, colors_.accent_text, 1, 5);
    if (focused(id)) focus_ring(r, 5);
    if (b.enabled) add_hit(id, r);
    hint(id, b.label);
  }

  // ---- widgets ----

  enum class Style { Normal, Primary, Danger };

  void button(ControlId id, Rect r, const Button& b, Style style = Style::Normal) {
    Color bg = hovered(id) ? colors_.hover : colors_.raised;
    Color fg = colors_.text;
    if (!b.enabled) {
      bg = colors_.raised.with_alpha(110);
      fg = colors_.disabled;
    } else if (b.active || style == Style::Danger) {
      if (b.tone == Tone::Bad || style == Style::Danger) {
        bg = hovered(id) ? rgb(0xd72635) : colors_.record;
        fg = rgb(0xffffff);
      }
    } else if (style == Style::Primary) {
      bg = hovered(id) ? colors_.accent_hover : colors_.accent;
      fg = colors_.on_accent;
    }
    const bool output = id.action == Action::ToggleRecording || id.action == Action::ToggleBroadcast;
    const bool primary = style == Style::Primary && output;
    if (primary) {
      bg = hovered(id) && b.enabled ? colors_.selection : colors_.primary;
      fg = b.enabled ? colors_.text : colors_.dim;
    }
    fill(r, bg, 7);
    if (output) stroke(r, primary ? (b.enabled ? colors_.focus : colors_.muted_accent) : colors_.border, 1, 7);
    std::string label = b.label;
    if (b.pending && b.enabled) fg = colors_.accent_text;
    if (b.pending && !label.empty() && label.compare(label.size() > 3 ? label.size() - 3 : 0, 3, "\xE2\x80\xA6") != 0) {
      label += "\xE2\x80\xA6";
    }
    if (id.action == Action::FillLayer) hint(id, "Fit the selection to this canvas");
    if (id.action == Action::AddTextOverlay) hint(id, "Add a text overlay");
    if (id.action == Action::AddImageOverlay) hint(id, "Add an image overlay");
    const float width = tw(label, kFont, true);
    if (output && width + 34 <= r.w) {
      const float left = r.x + (r.w - width - 24) / 2;
      icon(id.action == Action::ToggleRecording ? Icon::Record : Icon::Signal,
           {left, r.y, 16, r.h}, fg);
      text(label, {left + 24, r.y, width + 1, r.h}, fg, kFont, true);
    } else {
      const float size = r.h <= 26 ? kSmall : kFont;
      text(label, {r.x + 3, r.y, r.w - 6, r.h}, fg, size, true, TextAlign::Center);
    }
    if (b.pending) stroke(r, colors_.focus, 1, 8);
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
    text(f.label, {r.x, r.y, r.w, 16}, colors_.dim, kSmall);
    const Rect box{r.x, r.y + 18, r.w, 32};
    const bool is_focused = focused(id);
    fill(box, f.enabled ? colors_.window : colors_.window.with_alpha(140), 8);
    stroke(box, is_focused ? colors_.focus : colors_.border, is_focused ? 2 : 1, 8);
    const float avail = box.w - 20;
    const Rect inner{box.x + 10, box.y, avail, box.h};
    if (f.text.empty()) {
      text(f.placeholder, inner, colors_.disabled, kFont);
    } else {
      // Keep the caret in view: drop leading characters until the text before
      // the caret fits.
      std::size_t start = 0;
      const std::size_t cursor = std::min(f.cursor, f.text.size());
      while (start < cursor && tw(std::string_view(f.text).substr(start, cursor - start), kFont) > avail - 4) {
        start = utf8_next(f.text, start);
      }
      const auto visible = f.text.substr(start);
      text(visible, inner, f.enabled ? colors_.text : colors_.dim, kFont);
      if (is_focused && f.enabled) {
        const float cx = inner.x + tw(std::string_view(f.text).substr(start, cursor - start), kFont);
        fill({std::min(cx, inner.right() - 1), box.y + 7, 1.5f, box.h - 14}, colors_.accent_text);
      }
    }
    if (is_focused && f.enabled && f.text.empty()) fill({inner.x, box.y + 7, 1.5f, box.h - 14}, colors_.accent_text);
    if (f.enabled) add_hit(id, box);
  }

  // A small on/off switch. The state is also in the button's label.
  void toggle(ControlId id, Rect r, const Button& b, bool align_right = false) {
    const Rect track{align_right ? r.right() - 40 : r.x, r.y + (r.h - 18) / 2, 34, 18};
    fill(track, b.active ? colors_.accent : (hovered(id) ? colors_.hover : colors_.border), 9);
    fill({b.active ? track.right() - 16 : track.x + 2, track.y + 2, 14, 14},
         b.active ? colors_.on_accent : colors_.text, 7);
    if (b.active && colors_.focus != colors_.accent) stroke(track, colors_.focus, 1, 9);
    if (b.pending) stroke(track, colors_.accent_text, 1.5f, 9);
    if (focused(id)) focus_ring(track, 9);
    if (b.enabled) add_hit(id, r);
  }

  void segment(ControlId id, Rect r, const std::string& label, bool selected, bool pending = false) {
    const Color bg = selected ? colors_.hover : (hovered(id) ? colors_.hover : colors_.raised.with_alpha(0));
    fill(r, bg, 8);
    if (pending) stroke(r, colors_.focus, 1.5f, 8);
    text(label + (pending ? "\xE2\x80\xA6" : ""), {r.x + 2, r.y, r.w - 4, r.h},
         selected ? colors_.text : colors_.dim, kFont, selected, TextAlign::Center);
    if (focused(id)) focus_ring(r, 8);
    add_hit(id, r);
  }

  // Previous and next page of a list that does not fit.
  void pager(Action action, Rect r, std::size_t first, std::size_t last, std::size_t previous,
             std::size_t count) {
    const float bw = 28;
    const auto arrow = [&](Rect box, const char* glyph, bool enabled, std::size_t target) {
      const ControlId id = control(action, static_cast<std::int64_t>(target));
      fill(box, enabled && hovered(id) ? colors_.hover : colors_.raised.with_alpha(enabled ? 255 : 90), 6);
      text(glyph, box, enabled ? colors_.text : colors_.disabled, 15, true, TextAlign::Center);
      if (enabled) {
        if (focused(id)) focus_ring(box, 6);
        add_hit(id, box);
      }
    };
    arrow({r.x, r.y, bw, r.h}, "\xE2\x80\xB9", first > 0, previous);
    arrow({r.right() - bw, r.y, bw, r.h}, "\xE2\x80\xBA", last < count, last);
    text(std::to_string(first + 1) + "\xE2\x80\x93" + std::to_string(last) + " of " + std::to_string(count),
         {r.x + bw, r.y, r.w - 2 * bw, r.h}, colors_.dim, kSmall, false, TextAlign::Center);
  }

  // ---- regions ----

  void fullscreen(float w, float h) {
    const auto& c = v_.canvases[canvas_index(v_.layers.canvas)];
    const bool horizontal = c.id == CanvasId::Horizontal;
    const float aspect = horizontal ? 16.0f / 9 : 9.0f / 16;
    const float width = std::min(w, h * aspect);
    const float height = width / aspect;
    const Rect box{(w - width) / 2, (h - height) / 2, width, height};
    (horizontal ? frame_.preview : frame_.vertical_preview) = box;
    const bool present = horizontal ? in_.preview_present : in_.vertical_preview_present;
    fill({0, 0, w, h}, rgb(0));
    if (present && has_picture(c)) {
      frame_.ops.push_back(PreviewSurface{box, static_cast<int>(canvas_index(c.id))});
    } else {
      text(has_picture(c) ? "Waiting for the first frame…" : "No picture on this canvas",
           {0, h / 2 - 30, w, 26}, colors_.text, 18, true, TextAlign::Center);
      text("Click or press Esc to return to the studio", {0, h / 2 + 4, w, 24},
           colors_.dim, kFont, false, TextAlign::Center);
    }
    add_hit(control(Action::Fullscreen), {0, 0, w, h});
  }

  void tooltip(float w, float h) {
    for (const auto& hit : frame_.hits) {
      if (hit.id != *in_.hover) continue;
      const auto& box = hit.rect;
      const float width = std::min(340.0f, tw(help_, kSmall) + 22);
      const auto lines = wrap(width_fn(kSmall, false), help_, width - 20, 3);
      const float height = 14 + kLine * static_cast<float>(lines.size());
      const float x = std::clamp(box.x + (box.w - width) / 2, 8.0f, std::max(8.0f, w - width - 8));
      const float y = box.y > height + 16 ? box.y - height - 7 : std::min(h - height - 8, box.bottom() + 7);
      fill({x, y + 2, width, height}, rgb(0, 140), 7);
      fill({x, y, width, height}, colors_.hover, 7);
      stroke({x, y, width, height}, colors_.border, 1, 7);
      paragraph(help_, {x + 10, y + 7, width - 20, height - 14}, colors_.text, kSmall, 3);
      return;
    }
  }

  void divider(ControlId id, Rect hit, bool horizontal) {
    const bool active = hovered(id) || focused(id);
    const float cx = hit.x + hit.w / 2, cy = hit.y + hit.h / 2;
    const Rect grip = horizontal ? Rect{cx - 24, cy - 1, 48, 3} : Rect{cx - 1, cy - 16, 3, 32};
    if (active) fill(hit, colors_.selection, 3);
    fill(grip, active ? colors_.accent_text : colors_.border, 2);
    add_hit(id, hit);
    hint(id, horizontal ? "Drag to resize the dock" : "Drag to resize panels");
  }

  void dock(Rect r) {
    const auto& d = v_.workspace.dock;
    fill(r, colors_.surface);
    fill({0, r.y, r.w, 1}, colors_.divider);
    divider(control(Action::ResizeDock), {0, r.y, r.w, 6}, true);
    const float unit = d.pixels_per_unit(r.w);
    float x = 0;
    for (auto i = d.next(0); i < PanelCount; i = d.next(i + 1)) {
      const bool last = d.next(i + 1) == PanelCount;
      const float width = last ? r.w - x : d.minimum[i] + std::floor(d.weight[i] * unit);
      const float pad = width < d.minimum[i] + 10 ? 8 : 12;
      const Rect panel{x + pad, r.y + 6, width - 2 * pad, r.h - 14};
      switch (i) {
        case Scenes: scenes_card(panel); break;
        case Sources: sources_card(panel); break;
        case Mixer: mixer(panel); break;
        case Destinations: broadcast_card(panel); break;
        case Controls: controls(panel); break;
      }
      x += width;
      if (!last) {
        fill({x, r.y + 9, 1, r.h - 18}, colors_.divider);
        divider(control(Action::ResizePanel, static_cast<std::int64_t>(i)),
                {x - 4, r.y + 6, 8, r.h - 12}, false);
      }
    }
  }

  void panel_menu(float width) {
    frame_.hits.clear();
    const Rect menu{width - 272, kToolbarH + 6, 258, 272};
    fill({menu.x - 3, menu.y + 3, menu.w + 6, menu.h + 3}, rgb(0, 120), 12);
    fill(menu, colors_.bar, 10);
    stroke(menu, colors_.border, 1, 10);
    const float x = menu.x + 14;
    text("Studio panels", {x, menu.y + 8, 180, 26}, colors_.text, 14, true);
    tool(control(Action::Panels), {menu.right() - 36, menu.y + 7, 26, 26}, Button{"Close"}, "×");
    for (std::size_t i = 0; i < PanelCount; ++i) {
      const auto id = control(Action::TogglePanel, static_cast<std::int64_t>(i));
      const Rect row{x, menu.y + 40 + 34 * static_cast<float>(i), menu.w - 28, 30};
      const bool on = v_.workspace.dock.visible[i];
      if (hovered(id)) fill(row, colors_.hover, 6);
      text(kPanelNames[i], {x + 6, row.y, row.w - 54, row.h}, on ? colors_.text : colors_.dim);
      toggle(id, row, Button{kPanelNames[i], true, false, on}, true);
    }
    fill({x, menu.y + 216, menu.w - 28, 1}, colors_.divider);
    button(control(Action::ResetPanels), {x, menu.y + 228, menu.w - 28, 30}, Button{"Reset layout"});
  }

  void scenes_card(Rect r) {
    heading(r, "SCENES");
    const float x = r.x, w = r.w;
    const auto& s = v_.scenes;
    const float step_w = std::min(27.0f, std::floor((w - 52) / 4));
    const auto slot = [&](float n) { return Rect{r.right() - n * step_w, r.y + 2, step_w, 24}; };
    tool(control(Action::NewScene), slot(4), s.create, "+");
    tool(control(Action::DuplicateScene), slot(3), s.duplicate, Icon::Copy);
    tool(control(Action::RenameScene), slot(2), s.rename, "✎");
    tool(control(Action::RemoveScene), slot(1), s.remove, Icon::Trash);

    const float top = r.y + 34;
    float area = r.bottom() - top;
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
      if (row.active || hovered(id)) fill(box, row.active ? colors_.selection : colors_.hover, 7);
      fill({x + 8, y + 13, 7, 7}, row.active ? colors_.focus : colors_.border, 3.5f);
      if (row.pending) stroke(box, colors_.focus, 1.5f, 7);
      text(row.name + (row.pending ? "\xE2\x80\xA6" : ""), {box.x + 23, box.y, box.w - 28, box.h},
           colors_.text, kFont, row.active);
      hint(id, row.name);
      if (focused(id)) focus_ring(box, 7);
      add_hit(id, box);
    }
    if (paged) {
      pager(Action::ScrollScenes, {x, r.bottom() - kPagerH, w, kPagerH}, first, last,
            first >= per_page ? first - per_page : 0, count);
    }
  }

  void overlays_card(Rect r) {
    const float x = r.x, w = r.w;
    const auto& panel = v_.overlays;
    fill({x, r.y, w, 1}, colors_.divider);
    heading(r, "OVERLAYS");
    const float tools_w = std::min(154.0f, w - 72);
    const float image_w = std::floor(tools_w * 0.55f);
    button(control(Action::AddTextOverlay),
           {r.right() - tools_w, r.y + 4, tools_w - image_w - 3, 24}, panel.add_text);
    button(control(Action::AddImageOverlay),
           {r.right() - image_w, r.y + 4, image_w, 24}, panel.add_image);

    const float top = r.y + 34;
    float area = r.bottom() - top;
    const std::size_t count = panel.rows.size();
    if (count == 0) {
      paragraph(panel.empty_text, {x + 3, top, w - 6, area}, colors_.dim, kSmall, 2);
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
      fill(box, hovered(name) ? colors_.hover : colors_.raised.with_alpha(row.selected ? 255 : 90), 7);
      if (row.selected) fill({box.x, box.y + 6, 3, box.h - 12}, colors_.focus, 1.5f);
      text(row.name, {box.x + 10, box.y, box.w - 14, box.h},
           row.toggle.active ? (row.selected ? colors_.accent_text : colors_.text) : colors_.dim, kFont, row.selected);
      if (focused(name)) focus_ring(box, 7);
      add_hit(name, box);
      button(control(Action::EditOverlay, row.id), {x + w - 52, y, 52, row_h}, row.edit);
    }
    if (paged) {
      pager(Action::ScrollOverlays, {x, r.bottom() - kPagerH, w, kPagerH}, first, last,
            first >= per_page ? first - per_page : 0, count);
    }
  }

  void overlay_editor(float W, float H) {
    const auto& e = *v_.overlay_editor;
    const bool is_text = e.kind == OverlayKind::Text;
    const Rect r = modal_panel(W, H, 480, is_text ? 360 : 236);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text(e.title, {x, r.y + 18, w, 26}, colors_.text, 17, true);
    const float browse_w = e.browse ? 108 : 0;
    field(control(Action::FieldOverlay), {x, r.y + 52, w - browse_w, 52}, e.content);
    if (e.browse) {
      button(control(Action::BrowseImage), {x + w - 100, r.y + 70, 100, 32}, *e.browse);
    }
    float y = r.y + 112;
    if (is_text) {
      const auto row = [&](const char* title) {
        text(title, {x, y, w, 16}, colors_.dim, kSmall);
        fill({x, y + 18, w, 34}, colors_.window, 8);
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
    paragraph(e.hint, {x, y, w, 2 * kLine}, colors_.dim, kSmall, 2);

    const float by = r.bottom() - 18 - 34;
    button(control(Action::SaveOverlay), {r.right() - 20 - 100, by, 100, 34}, e.save, Style::Primary);
    button(control(Action::CancelOverlay), {r.right() - 20 - 100 - 10 - 100, by, 100, 34}, e.cancel);
    if (e.remove) button(control(Action::DeleteOverlay), {x, by, 100, 34}, *e.remove, Style::Danger);
  }

  void sources_card(Rect r) {
    heading(r, "SOURCES");
    const auto& panel = v_.layers;
    button(control(Action::FillLayer), {r.right() - 98, r.y + 2, 98, 25}, panel.fill);

    float y = r.y + 32;
    for (const auto& row : panel.rows) {
      const bool screen = row.slot == SourceSlot::Screen;
      const SourceRow& src = screen ? v_.screen : v_.camera;
      const ControlId name = control(Action::SelectLayer, row.slot);
      const Rect box{r.x, y, r.w - 56, 26};
      if (row.selected || hovered(name)) fill(box, row.selected ? colors_.selection : colors_.hover, 6);
      const Color c = row.toggle.active ? colors_.text : colors_.dim;
      icon(screen ? Icon::Screen : Icon::Camera, {r.x + 6, y, 16, 26}, c);
      text(src.active ? src.title : row.name, {r.x + 29, y, box.w - 32, 26}, c, kFont, row.selected);
      if (focused(name)) focus_ring(box, 6);
      add_hit(name, box);
      hint(name, "Drag to reorder · " + src.status.text + " · " + src.name);
      if (v_.workspace.dragging_source == row.slot) stroke(box, colors_.accent_text, 1, 6);
      if (v_.workspace.can_drop && v_.workspace.dragging_source != row.slot) {
        const float edge = row.raises ? y + 53 : y - 3;
        fill({r.x, edge, r.w, 3}, colors_.focus, 1.5f);
        fill({r.x - 2, edge - 2, 7, 7}, colors_.accent_text, 3.5f);
      }
      tool(control(Action::SwapLayers, row.slot), {r.right() - 54, y, 26, 26},
           Button{row.raises ? "Move up" : "Move down", row.swap.enabled, row.swap.pending},
           row.raises ? "↑" : "↓");
      const auto eye = control(Action::ToggleLayer, row.slot);
      const Rect visibility{r.right() - 26, y, 26, 26};
      tool(eye, visibility, row.toggle, Icon::Eye);
      if (!row.toggle.active) fill({visibility.x + 3, y + 12, 20, 2}, colors_.disabled, 1);
      hint(eye, (row.toggle.active ? "Hide " : "Show ") + row.name);
      device(src, {r.x + 2, y + 27, r.w - 2, 25});
      y += 56;
    }
    y += 4;
    overlays_card({r.x, y, r.w, r.bottom() - y});
  }

  // The arrow buttons keep their glyph while pending instead of gaining "…".
  static Button plain(Button b) {
    if (b.pending) b.enabled = false;
    b.pending = false;
    return b;
  }

  void toolbar(float width) {
    fill({0, 0, width, kToolbarH}, colors_.bar);
    fill({0, kToolbarH - 1, width, 1}, colors_.divider);
    fill({15, 11, 26, 26}, colors_.accent, 7);
    icon(Icon::Signal, {15, 11, 26, 26}, colors_.on_accent);
    text("OBSUnix", {50, 0, 78, kToolbarH}, colors_.text, 15, true);
    const bool compact = width < 1020;
    const float layouts_w = compact ? 276 : std::min(width - 674, 396.0f);
    const float layouts_x = std::floor(std::min((width - layouts_w) / 2, width - layouts_w - 411));
    text("/", {130, 0, 12, kToolbarH}, colors_.disabled, 15);
    for (const auto& scene : v_.scenes.rows) {
      if (scene.active) text(scene.name, {144, 0, layouts_x - 150, kToolbarH}, colors_.dim, 14);
    }

    const Rect layouts{layouts_x, 7, layouts_w, 34};
    fill(layouts, colors_.window, 8);
    stroke(layouts, colors_.divider, 1, 8);
    float x = layouts.x + 3;
    for (const auto& l : v_.layouts) {
      const bool combined = l.layout == Layout::ScreenWithCameraOverlay;
      const float sw = combined ? 138 : (layouts.w - 144) / 2;
      const auto id = control(Action::SetLayout, l.layout);
      const auto label = compact && !combined ? (l.layout == Layout::ScreenOnly ? "Screen" : "Camera")
                                              : l.label;
      segment(id, {x, 10, sw, 28}, label, l.selected, l.pending);
      hint(id, "Apply " + l.label + " to both canvases");
      x += sw;
    }

    const Rect group{width - 401, 7, 218, 34};
    fill(group, colors_.window, 8);
    stroke(group, colors_.border, 1, 8);
    x = group.x + 3;
    for (const auto& c : v_.canvases) {
      const ControlId id = control(Action::EditCanvas, c.id);
      const bool horizontal = c.id == CanvasId::Horizontal;
      const Rect box{x, 10, horizontal ? 117.0f : 95.0f, 28};
      if (c.editing || hovered(id)) fill(box, c.editing ? colors_.hover : colors_.raised, 6);
      const Color fg = c.editing ? colors_.text : colors_.dim;
      icon(horizontal ? Icon::Screen : Icon::Phone, {x + 8, 10, 16, 28}, fg);
      text(c.title, {x + 30, 10, box.w - 32, 28}, fg, kFont, c.editing);
      if (focused(id)) focus_ring(box, 6);
      add_hit(id, box);
      hint(id, "Edit the " + c.title + " canvas");
      x = box.right();
    }
    tool(control(Action::UndoScene), {width - 177, 9, 30, 30}, v_.scenes.undo, "↶");
    tool(control(Action::RedoScene), {width - 146, 9, 30, 30}, v_.scenes.redo, "↷");
    fill({width - 113, 14, 1, 20}, colors_.border);
    tool(control(Action::Fullscreen), {width - 108, 9, 32, 30},
         Button{"Fullscreen preview · F11 · Esc to exit"}, Icon::Expand);
    tool(control(Action::Panels), {width - 75, 9, 32, 30},
         Button{"Show, hide or reset panels"}, Icon::Panels);
    tool(control(Action::OpenVideo), {width - 41, 9, 32, 30}, Button{"Video settings"}, Icon::Settings);
  }

  void preview_card(Rect r) {
    const float caption_h = v_.recording.detail.empty() ? 26 : 40;
    const float area_top = r.y + 36;
    const float area_h = std::max(40.0f, r.bottom() - caption_h - kCanvasHitMargin - area_top);
    const float gap = 2 * kCanvasHitMargin + 6;
    const float inner_w = std::max(0.0f, r.w - 2 * (kCanvasHitMargin + 4));

    // Both canvases share one height. Changing the editing target never moves
    // the picture under a drag, even when the available width limits the fit.
    const float height = std::floor(std::min(area_h, (inner_w - gap) / (16.0f / 9 + 9.0f / 16)));
    const float h_w = std::round(height * 16 / 9);
    const float v_w = std::round(height * 9 / 16);
    const float x = r.x + std::floor((r.w - h_w - gap - v_w) / 2);
    const float y = area_top + std::floor((area_h - height) / 2);

    frame_.preview = {x, y, h_w, height};
    frame_.vertical_preview = {x + h_w + gap, y, v_w, height};
    canvas(v_.canvases[0], frame_.preview, in_.preview_present);
    canvas(v_.canvases[1], frame_.vertical_preview, in_.vertical_preview_present);

    const Rect bottom{x, r.bottom() - caption_h, h_w + gap + v_w, caption_h - 2};
    if (v_.notice) {
      notice(bottom);
      return;
    }
    if (!v_.recording.detail.empty()) {
      paragraph(v_.recording.detail, {bottom.x, bottom.y + 3, bottom.w, 2 * kLine},
                tone_color(v_.recording.detail_tone), kSmall, 2);
      return;
    }
    const auto geometry = v_.layers.position + "  ·  " + v_.layers.size;
    const float reserved = bottom.w < 500 ? 0 : tw(geometry, kSmall) + 14;
    text(geometry, {bottom.right() - reserved, bottom.y, reserved, bottom.h},
         colors_.dim, kSmall, false, TextAlign::Right);
    const auto& edited = v_.canvases[canvas_index(v_.layers.canvas)];
    if (edited.has_video) {
      text(edited.caption, {x, bottom.y, bottom.w - reserved, bottom.h}, colors_.dim, kSmall);
    } else {
      const float title_w = std::min(tw(edited.empty_title, kSmall, true), bottom.w);
      text(edited.empty_title, {bottom.x, bottom.y, title_w + 1, bottom.h}, colors_.text, kSmall, true);
      if (edited.id == CanvasId::Vertical || !edited.overlays.empty()) {
        text(edited.empty_detail,
             {bottom.x + title_w + 10, bottom.y, bottom.w - title_w - reserved - 10, bottom.h},
             colors_.dim, kSmall);
      }
    }
  }

  static bool has_picture(const CanvasView& c) {
    return c.has_video || std::any_of(c.overlays.begin(), c.overlays.end(),
                                      [](const OverlayView& o) { return o.visible; });
  }

  void canvas(const CanvasView& c, Rect area, bool present) {
    // Title and the outputs that show this canvas.
    float right = area.right();
    for (auto it = c.uses.rbegin(); it != c.uses.rend(); ++it) {
      const float bw = tw(it->text, kSmall, true) + 26;
      badge(right, area.y - 26, *it, bw);
      right -= bw + 4;
    }
    const float indent = c.editing ? 14 : 0;
    if (c.editing) fill({area.x, area.y - 20, 7, 7}, colors_.focus, 3.5f);
    text(c.title, {area.x + indent, area.y - 27, right - area.x - indent - 2, 20},
         c.editing ? colors_.text : colors_.dim, kFont, c.editing);

    fill(area, colors_.backdrop);
    const bool picture = present && has_picture(c);
    if (picture) frame_.ops.push_back(PreviewSurface{area, static_cast<int>(canvas_index(c.id))});

    // Placeholders where a layer has no picture, so the composition can be
    // edited before (or without) frames.
    for (std::size_t i = 0; i < c.layers.size(); ++i) {
      const auto& layer = c.layers[i];
      if (!layer.visible || (picture && layer.source_active)) continue;
      const Rect box = layer_box(area, layer.rect);
      if (box.w < 1 || box.h < 1) continue;
      const Color tint = layer.slot == SourceSlot::Screen ? colors_.accent : colors_.accent_text;
      // Over a picture, a fill would tint what is composed above this layer.
      if (!picture) fill(box, tint.with_alpha(layer.slot == SourceSlot::Screen ? 14 : 28));
      stroke(box, tint.with_alpha(85), 1);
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
      if (!picture && box.w >= 350 && box.h >= 145 && !layer.source_active &&
          layer.rect == LayerRect{} && c.overlays.empty()) {
        const bool screen = layer.slot == SourceSlot::Screen;
        const float cx = box.x + box.w / 2;
        const Rect tile{cx - 24, cy - 53, 48, 48};
        fill(tile, colors_.selection, 14);
        stroke(tile, colors_.accent.with_alpha(75), 1, 14);
        icon(screen ? Icon::Screen : Icon::Camera, tile, colors_.accent_text);
        text(screen ? "Screen preview" : "Camera preview",
             {box.x, cy + 5, box.w, 24}, colors_.text, 17, true, TextAlign::Center);
        const std::string detail = v_.workspace.dock.visible[Sources]
                                       ? c.empty_detail : "Open Panels to show Sources.";
        text(detail, {box.x + 8, cy + 33, box.w - 16, 20}, colors_.dim, kFont, false, TextAlign::Center);
      } else if (box.h >= 110 && box.w >= 106) {
        const float cx = box.x + box.w / 2;
        const Rect symbol{cx - 19, cy - 40, 38, 38};
        fill(symbol, colors_.selection, 11);
        icon(layer.slot == SourceSlot::Screen ? Icon::Screen : Icon::Camera, symbol, colors_.accent_text);
        text(layer.name, {box.x + 4, cy + 5, box.w - 8, 20}, colors_.text, 14, true, TextAlign::Center);
        text(note, {box.x + 4, cy + 26, box.w - 8, 18}, colors_.dim, kSmall, false, TextAlign::Center);
      } else if (box.h >= 40 && box.w >= 48) {
        text(layer.name, {box.x + 4, cy - 17, box.w - 8, 17}, colors_.text, kSmall, true, TextAlign::Center);
        text(note, {box.x + 4, cy, box.w - 8, 16}, colors_.dim, kSmall, false, TextAlign::Center);
      } else if (box.h >= 16 && box.w >= 48) {
        text(layer.name, {box.x + 4, cy - 8, box.w - 8, 16}, colors_.text, kSmall, true, TextAlign::Center);
      }
    }
    if (!c.layers[0].visible && !c.layers[1].visible) {
      text("Both layers hidden", {area.x + 4, area.y + area.h / 2 - 10, area.w - 8, 20}, colors_.dim,
           kSmall, false, TextAlign::Center);
    }

    // The engine draws overlays into the picture; without one, show their boxes.
    if (!picture) {
      for (const auto& o : c.overlays) {
        const Rect box = layer_box(area, o.rect);
        if (!o.visible || box.w < 1 || box.h < 1) continue;
        fill(box, colors_.raised.with_alpha(220));
        if (box.h >= 12) text(o.name, {box.x + 3, box.y, box.w - 6, box.h}, colors_.text, kSmall, false,
                              TextAlign::Center);
      }
    }

    stroke({area.x - 1, area.y - 1, area.w + 2, area.h + 2}, colors_.divider, 1);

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
    if (focused(id)) stroke(grown, colors_.focus, 2, 6);
    add_hit(id, grown);
  }

  void selection(Rect area, const LayerRect& rect, bool visible, bool pending) {
    const Rect box = layer_box(area, rect);
    if (box.w < 1 || box.h < 1) return;
    if (!visible) {
      stroke(box, colors_.dim.with_alpha(150), 1);
      return;
    }
    const Color line = pending ? colors_.accent_text : colors_.focus;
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
    fill(r, colors_.raised, 8);
    stroke(r, c, 1.5f, 8);
    const Rect close{r.right() - 26, r.y + 2, 24, r.h - 4};
    text(v_.notice->text, {r.x + 10, r.y, r.w - 42, r.h}, colors_.text, kSmall);
    const ControlId id = control(Action::DismissNotice);
    fill(close, hovered(id) ? colors_.hover : colors_.raised, 6);
    text("\xC3\x97", close, colors_.text, 16, true, TextAlign::Center);
    if (focused(id)) focus_ring(close, 6);
    add_hit(id, close);
  }

  // Source pickers share a row with the remove/cancel action. Keep the
  // picker rect even while its menu owns the hit list.
  void device(const SourceRow& s, Rect r) {
    const auto id = control(Action::ChooseSource, s.slot);
    const Rect box{r.x, r.y, r.w - (s.remove.enabled ? 28 : 0), r.h};
    rects_.push_back({id, box});
    if (hovered(id)) fill(box, colors_.hover, 5);
    const bool issue = !s.detail.empty() || (!s.active && s.status.tone != Tone::Neutral);
    const Color c = issue ? tone_color(s.status.tone == Tone::Good ? s.detail_tone : s.status.tone)
                          : s.active ? colors_.dim : colors_.accent_text;
    std::string label = s.active ? s.name : s.choose.label;
    if (!s.active && s.slot == SourceSlot::SystemAudio) label = "Capture audio…";
    if (!s.active && s.slot == SourceSlot::Camera) label = "Choose camera…";
    if (!s.active && s.slot == SourceSlot::Microphone) label = "Choose microphone…";
    if (issue) label = s.active ? s.detail : s.status.text;
    if (s.active && !issue) fill({box.x + 4, box.y + 10, 6, 6}, colors_.good, 3);
    const float indent = s.active && !issue ? 16 : 4;
    text(label, {box.x + indent, box.y, box.w - indent - 20, box.h}, c, kSmall);
    text("⌄", {box.right() - 20, box.y - 3, 20, box.h}, c, 15, false, TextAlign::Center);
    if (s.choose.pending) stroke(box, colors_.accent_text, 1, 5);
    if (focused(id)) focus_ring(box, 5);
    if (s.choose.enabled) add_hit(id, box);
    hint(id, s.status.text + " · " + (s.detail.empty() ? s.name : s.detail) + " · " + s.choose.label);
    if (s.remove.enabled) {
      tool(control(Action::RemoveSource, s.slot), {r.right() - 25, r.y, 25, r.h}, s.remove, "×");
    }
  }

  void mixer(Rect r) {
    heading(r, "AUDIO MIXER");
    const auto id = control(Action::ToggleMicDenoise);
    const auto& filter = v_.mic.denoise;
    const bool compact = r.w < 221;
    const float width = compact ? 68 : 130;
    const Rect box{r.right() - width, r.y + 2, width, 24};
    Button toggle = filter;
    if (compact) toggle.label = filter.tone == Tone::Bad ? "Mic FX !" : filter.active ? "FX on" : "FX off";
    button(id, box, toggle);
    if (filter.active && filter.tone != Tone::Bad) stroke(box, colors_.good, 1, 7);
    hint(id, filter.tone == Tone::Bad ? "DeepFilterNet unavailable. Microphone audio is unfiltered."
                                     : "DeepFilterNet · Reduce background noise on the microphone");
    const float half = std::floor((r.h - 32) / 2);
    audio_row({r.x, r.y + 32, r.w, half}, v_.mic, Action::MicGain, Action::ToggleMute);
    fill({r.x, r.y + 32 + half, r.w, 1}, colors_.divider);
    audio_row({r.x, r.y + 33 + half, r.w, half - 1}, v_.system_audio, Action::SystemGain,
              Action::ToggleSystemMute);
  }

  void audio_row(Rect r, const AudioStripView& m, Action gain, Action mute) {
    const float y = r.y + std::floor((r.h - 94) / 2);
    text(m.device.title, {r.x + 3, y, r.w - 55, 20}, colors_.text, kFont, true);
    device(m.device, {r.x, y + 21, r.w, 25});
    if (gain == Action::SystemGain && !m.device.active) {
      paragraph(m.device.detail.empty() ? "Capture the sound playing on your desktop." : m.device.detail,
                {r.x + 4, y + 52, r.w - 8, 3 * kLine}, tone_color(m.device.detail_tone), kSmall, 3);
      return;
    }

    text(m.gain_text, {r.right() - 52, y, 50, 20}, m.gain_pending ? colors_.accent_text : colors_.dim,
         kSmall, false, TextAlign::Right);
    const Rect meter{r.x + 2, y + 52, r.w - 4, 6};
    const float level = m.level && m.meter_live ? std::clamp(*m.level, 0.0f, 1.0f) : 0;
    const auto band = [&](float from, float to, Color color) {
      const Rect strip{meter.x + meter.w * from, meter.y, meter.w * (to - from), meter.h};
      fill(strip, color.with_alpha(70));
      if (level > from) {
        fill({strip.x, strip.y, meter.w * (std::min(level, to) - from), strip.h}, color);
      }
    };
    band(0, 0.70f, colors_.good);
    band(0.70f, 0.90f, colors_.warn);
    band(0.90f, 1, colors_.bad);

    button(control(mute), {r.x, y + 66, 72, 26}, m.mute);
    const Rect slider{r.x + 86, y + 66, r.w - 96, 26};
    const float cy = slider.y + 13;
    const float frac = std::clamp(m.gain / m.gain_max, 0.0f, 1.0f);
    fill({slider.x, cy - 3, slider.w, 6}, colors_.selection, 3);
    if (frac > 0) fill({slider.x, cy - 3, slider.w * frac, 6}, colors_.focus, 3);
    fill({slider.x + slider.w / m.gain_max - 0.5f, cy - 6, 1, 12}, colors_.dim);
    const Rect knob{slider.x + slider.w * frac - 7, cy - 7, 14, 14};
    fill(knob, colors_.window, 7);
    stroke(knob, hovered(control(gain)) || m.gain_pending ? colors_.text : colors_.focus, 1.5f, 7);
    if (focused(control(gain))) focus_ring(slider, 6);
    add_hit(control(gain), slider);
  }

  void video_dialog(float W, float H) {
    const auto& d = *v_.video_dialog;
    const Rect r = modal_panel(W, H, 480, 340);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text("Video settings", {x, r.y + 18, w, 26}, colors_.text, 17, true);

    float y = r.y + 54;
    const auto row = [&](const char* title, std::size_t count, auto&& each) {
      text(title, {x, y, w, 16}, colors_.dim, kSmall);
      fill({x, y + 18, w, 34}, colors_.window, 8);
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
    paragraph(d.hint, {x, y, w, 2 * kLine + 2}, d.locked ? colors_.warn : colors_.dim, kSmall, 2);

    button(control(Action::CloseVideo), {r.right() - 20 - 100, r.bottom() - 18 - 34, 100, 34},
           d.done, Style::Primary);
  }

  void controls(Rect r) {
    heading(r, "CONTROLS");
    const auto& b = v_.broadcast;
    const auto& o = v_.recording;
    const float bh = std::min(std::floor((r.h - 176) / 2), 42.0f);
    float y = r.y + 32;
    button(control(Action::ToggleBroadcast), {r.x, y, r.w, bh}, b.action,
           b.action.active ? Style::Danger : Style::Primary);
    y += bh;
    std::string note = b.hint.empty() ? b.status.text : b.hint;
    if (b.hint.empty() && !b.action.active && b.status.tone == Tone::Neutral) {
      const auto count = std::count_if(b.rows.begin(), b.rows.end(),
                                       [](const DestinationRow& row) { return row.toggle.active; });
      note = std::to_string(count) + (count == 1 ? " destination enabled" : " destinations enabled");
    }
    text(note, {r.x, y, r.w, 26}, tone_color(b.status.tone), kSmall, false, TextAlign::Center);
    y += 28;
    button(control(Action::ToggleRecording), {r.x, y, r.w, bh}, o.action,
           o.action.tone == Tone::Bad ? Style::Danger : Style::Normal);
    y += bh;
    const auto state = !o.hint.empty() && o.detail.empty()
                           ? o.hint
                           : o.status.text + (o.elapsed.empty() ? "" : "  " + o.elapsed);
    text(state, {r.x, y, r.w, 26}, tone_color(o.status.tone), kSmall, false, TextAlign::Center);
    y += 28;

    field(control(Action::EditLocation), {r.x, y, r.w - (o.choose_folder ? 84 : 0), 52}, v_.location);
    if (o.choose_folder) {
      button(control(Action::ChooseRecordingFolder), {r.right() - 80, y + 18, 80, 32}, *o.choose_folder);
      hint(control(Action::ChooseRecordingFolder), v_.location.text);
    }
    y += 54;
    if (o.recover) {
      button(control(Action::RecoverRecording), {r.x, y, o.show_open_folder ? 83.0f : r.w, 26}, *o.recover);
    }
    if (o.show_open_folder) {
      const float offset = o.recover ? 88 : 0;
      button(control(Action::OpenFolder), {r.x + offset, y, r.w - offset, 26}, o.open_folder);
    }
  }

  float destination_height(const DestinationRow& row, float inner_w) const {
    if (row.detail.empty()) return kDestinationRowH;
    return kDestinationRowH +
           kLine * static_cast<float>(wrap(width_fn(kSmall, false), row.detail, inner_w, 2).size());
  }

  void broadcast_card(Rect r) {
    const auto& b = v_.broadcast;
    const float x = r.x, w = r.w;
    const float bottom = r.bottom();
    const float top = r.y + 34;
    if (v_.chat) {
      const float destinations = std::min(126.0f, w - 83);
      segment(control(Action::BroadcastTab, std::int64_t{0}), {x, r.y + 1, destinations, 26},
              "Destinations", !v_.chat->open);
      segment(control(Action::BroadcastTab, std::int64_t{1}), {x + destinations, r.y + 1, 52, 26},
              "Chat", v_.chat->open);
      if (v_.chat->open) {
        button(control(Action::OpenAccounts), {x, bottom - 30, w, 30}, v_.chat->manage);
        chat({x, top, w, bottom - 38 - top});
        return;
      }
    } else {
      heading(r, "DESTINATIONS");
    }

    float area = bottom - top;
    if (b.rows.empty()) {
      const float y = top + std::floor((area - 134) / 2);
      const float center = std::floor(x + w / 2);
      service_icon(ServiceIcon::YouTube, center - 41, y);
      service_icon(ServiceIcon::Twitch, center - 10, y);
      service_icon(ServiceIcon::Facebook, center + 21, y);
      text("Where will you go live?", {x, y + 28, w, 22}, colors_.text, kFont, true, TextAlign::Center);
      float line_y = y + 54;
      for (const auto& line : wrap(width_fn(kSmall, false), b.empty_text, w - 8, 2)) {
        text(line, {x, line_y, w, kLine}, colors_.dim, kSmall, false, TextAlign::Center);
        line_y += kLine;
      }
      const float bw = std::min(w, 220.0f);
      button(control(Action::AddDestination), {center - bw / 2, y + 102, bw, 32}, b.add);
      return;
    }
    tool(control(Action::AddDestination), {r.right() - 28, r.y, 28, 28}, b.add, "+");

    // Rows differ in height, so pages are filled greedily from the top.
    const float inner_w = w - 8;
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
      pager(Action::ScrollDestinations, {x, bottom - kPagerH, w, kPagerH}, first, last, previous,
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
      service_icon(row.platform == Platform::Twitch ? ServiceIcon::Twitch : ServiceIcon::YouTube,
                   r.x + 42, y + 1);
      const bool wide = r.w >= 236;
      if (wide) text(platform_name(row.platform), {r.x + 69, y, 64, 22}, colors_.text, kSmall, true);
      const float offset = wide ? 136 : 70;
      text(row.note, {r.x + offset, y, r.w - offset, 22}, tone_color(row.tone), kSmall);
      hint(control(Action::ToggleChat, row.platform), std::string(platform_name(row.platform)) + " chat");
      y += 26;
    }
    fill({r.x, y + 2, r.w, 1}, colors_.raised);
    y += 8;
    const float room = r.bottom() - y;
    if (room < kLine) return;
    if (c.lines.empty()) {
      paragraph(c.empty_text, {r.x, y, r.w, room}, colors_.dim, kSmall, 3);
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
      text(line.author, {r.x + 10, line_y, r.w - 10, kLine}, line.highlighted ? colors_.accent_text : colors_.dim,
           kSmall, true);
      float ty = line_y + kLine;
      for (const auto& row : it->rows) {
        text(row, {r.x + 10, ty, r.w - 10, kLine}, colors_.text, kSmall);
        ty += kLine;
      }
      line_y += it->height;
    }
  }

  void visibility_picker(float x, float y, float w, Visibility selected) {
    text("Who can watch", {x, y, w, 18}, colors_.text, kSmall);
    fill({x, y + 20, w, 34}, colors_.window, 8);
    const float third = (w - 6) / 3;
    for (const auto who : kVisibilities) {
      segment(control(Action::ChooseVisibility, static_cast<std::int64_t>(who)),
              {x + 3 + third * static_cast<float>(who), y + 23, third, 28},
              visibility_name(who), selected == who);
    }
  }

  // Four visible lines, keeping byte offsets through word wrapping so the
  // caret follows UTF-8 edits and pasted paragraphs.
  void description_field(float x, float y, float w, const FieldView& f) {
    const auto id = control(Action::FieldStreamDescription);
    const Rect box{x, y + 18, w, 86};
    text(f.label, {x, y, w - 110, 16}, colors_.dim, kSmall);
    const auto count = utf8_length(f.text);
    text(std::to_string(count) + " / 5000", {x + w - 108, y, 108, 16},
         count > 5000 ? colors_.bad : colors_.dim, kSmall, false, TextAlign::Right);
    fill(box, colors_.window, 8);
    stroke(box, focused(id) ? colors_.focus : colors_.border, focused(id) ? 2 : 1, 8);
    add_hit(id, box);
    const std::string_view value = f.text;
    std::vector<std::size_t> lines{0};
    float width = 0;
    std::size_t word = 0;
    for (std::size_t i = 0; i < value.size();) {
      const auto next = utf8_next(value, i);
      if (value[i] == '\n') {
        lines.push_back(next);
        width = 0;
      } else {
        width += tw(value.substr(i, next - i), kFont);
        if (width > w - 24 && i > lines.back()) {
          lines.push_back(word > lines.back() ? word : i);
          width = tw(value.substr(lines.back(), next - lines.back()), kFont);
        }
        if (value[i] == ' ') word = next;
      }
      i = next;
    }
    const std::size_t caret = std::upper_bound(lines.begin(), lines.end(), f.cursor) - lines.begin() - 1;
    const std::size_t first = caret > 3 ? caret - 3 : 0;
    for (auto i = first; i < std::min(lines.size(), first + 4); ++i) {
      const auto end = i + 1 < lines.size() ? lines[i + 1] : value.size();
      auto line = value.substr(lines[i], end - lines[i]);
      if (line.ends_with('\n')) line.remove_suffix(1);
      const Rect row{x + 10, box.y + 7 + (i - first) * 18, w - 20, 18};
      if (value.empty()) text(f.placeholder, row, colors_.disabled);
      else text(std::string(line), row, colors_.text);
      if (focused(id) && i == caret) {
        const float cx = row.x + tw(line.substr(0, f.cursor - lines[i]), kFont);
        fill({cx, row.y + 1, 1.5f, 16}, colors_.accent_text);
      }
    }
  }

  void accounts_dialog(float W, float H) {
    const auto& d = *v_.accounts_dialog;
    const Rect r = modal_panel(W, H, 480, 420);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text("Accounts and title", {x, r.y + 18, w, 26}, colors_.text, 17, true);
    fill({x, r.y + 52, w, 34}, colors_.window, 8);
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
      visibility_picker(x, y, w, *d.visibility);
      y += 62;
    }
    if (d.add_destination) {
      button(control(Action::AddAccountDestination), {x, y, w, 30}, *d.add_destination);
      y += 36;
    }
    if (!d.code.empty()) {
      text(d.url, {x, y, w, 20}, colors_.text, kFont);
      fill({x, y + 26, w, 52}, colors_.window, 8);
      text(d.code, {x, y + 26, w, 52}, colors_.accent_text, 24, true, TextAlign::Center);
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
    const float x = r.x + 4, w = r.w - 8;
    const auto edit = control(Action::EditDestination, row.id);
    const auto enable = control(Action::ToggleDestination, row.id);
    const bool vertical = row.canvas == CanvasId::Vertical;
    service_icon(row.service, x - 2, r.y + 10);
    const float name_width = tw(row.name, kFont, true);
    const bool tag = vertical && name_width + 66 <= w - 87;
    text(row.name, {x + 23, r.y + 2, w - 87, 19}, row.toggle.active ? colors_.text : colors_.dim, kFont, true);
    if (tag) {
      const Rect chip{x + 30 + name_width, r.y + 3, 58, 17};
      fill(chip, colors_.selection, 5);
      text("Vertical", chip, colors_.accent_text, 11, true, TextAlign::Center);
    }
    tool(edit, {r.right() - 66, r.y, 24, 22}, row.edit, "✎");
    toggle(enable, {r.right() - 38, r.y, 34, 22}, row.toggle);
    const auto state = row.status.text + (row.elapsed.empty() ? "" : "  " + row.elapsed);
    const float state_w = std::min(tw(state, kSmall) + 1, w - 23 - (row.retry ? 55 : 0));
    text(state, {x + 23, r.y + 22, state_w, 18}, tone_color(row.status.tone), kSmall);
    if (row.retry) {
      button(control(Action::RetryDestination, row.id), {x + w - 52, r.y + 22, 52, 20},
             plain(*row.retry));
    }
    const float target_w = w - 31 - state_w - (row.retry ? 55 : 0);
    // Keep the canvas visible in tight rows. The full public target is also
    // available on hover and keyboard focus, including while editing is locked.
    const std::string compact = vertical ? "9:16" : "16:9";
    const auto& target = tw(row.target, kSmall) <= target_w ? row.target : compact;
    if (!tag || target == row.target) {
      text(target, {x + 31 + state_w, r.y + 22, target_w, 18}, vertical ? colors_.accent_text : colors_.dim, kSmall);
    }
    hint(enable, row.name + " · " + row.target);
    hint(edit, row.edit.label + " " + row.name + " · " + row.target);
    if (!row.detail.empty()) {
      paragraph(row.detail, {x, r.y + kDestinationRowH, w, r.h - kDestinationRowH},
                tone_color(row.detail_tone), kSmall, 2);
    }
  }

  void status_bar(Rect r) {
    fill(r, colors_.bar);
    fill({r.x, r.y, r.w, 1}, colors_.divider);
    const Color c = tone_color(v_.session.tone);
    fill({r.x + kMargin, r.y + 10, 8, 8}, c, 4);
    const float width = std::min(tw(v_.session.text, kSmall, true), r.w * 0.45f);
    text(v_.session.text, {r.x + kMargin + 16, r.y, width + 1, r.h}, c, kSmall, true);
    const float left = r.x + kMargin + 32 + width;
    float right = r.right() - kMargin;
    const auto figure = [&](const std::string& label) {
      if (label.empty()) return;
      const float w = std::min(tw(label, kSmall), right - left);
      text(label, {right - w, r.y, w, r.h}, colors_.dim, kSmall, false, TextAlign::Right);
      right -= w + 2 * kGap;
    };
    figure(v_.usage);
    if (help_.empty() || tw(help_, kSmall) + tw(v_.video.summary, kSmall) + 2 * kGap <= right - left) {
      figure(v_.video.summary);
    }
    text(help_.empty() ? v_.session_detail : help_, {left, r.y, right - left, r.h}, colors_.dim, kSmall);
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
    fill({r.x - 1, r.y - 1, r.w + 2, r.h + 2}, colors_.border, kRadius + 1);
    fill(r, colors_.raised, kRadius);
    text(m.title, {r.x + kPad, r.y + 6, r.w - 2 * kPad, 24}, colors_.dim, kSmall, true);
    float iy = r.y + 34;
    if (m.items.empty()) {
      text(m.empty_text, {r.x + kPad, iy, r.w - 2 * kPad, 24}, colors_.dim, kFont);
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
    if (hovered(id) || focused(id)) fill(r, colors_.hover, 6);
    text(label, {r.x + 10, r.y, r.w - 20, r.h}, current ? colors_.accent_text : colors_.text, kFont);
    if (focused(id)) stroke(r, colors_.focus, 2, 6);
    add_hit(id, r);
  }

  // Dims the studio and returns a centered panel that takes all input.
  Rect modal_panel(float W, float H, float want_w, float h) {
    frame_.hits.clear();
    fill({0, 0, W, H}, {0, 0, 0, 170});
    const float w = std::min(want_w, W - 2 * kMargin);
    const Rect r{std::floor((W - w) / 2), std::floor((H - h) / 2), w, h};
    fill({r.x - 1, r.y - 1, r.w + 2, r.h + 2}, colors_.border, kRadius + 1);
    fill(r, colors_.surface, kRadius);
    return r;
  }

  void prompt(float W, float H) {
    const auto& p = *v_.prompt;
    const float body_h = p.body.empty() ? 0 : 44;
    const float field_h = p.field ? 64 : 0;
    const Rect r = modal_panel(W, H, 440, 54 + body_h + field_h + 62);
    const float x = r.x + 20;
    const float w = r.w - 40;
    text(p.title, {x, r.y + 18, w, 26}, colors_.text, 17, true);
    float y = r.y + 52;
    if (!p.body.empty()) {
      paragraph(p.body, {x, y, w, 36}, colors_.dim, kFont, 2);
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
    text(e.title, {x, r.y + 18, w, 26}, colors_.text, 17, true);
    fill({x, r.y + 52, w, 34}, colors_.window, 8);
    const float each = (w - 6) / static_cast<float>(kStreamServices.size());
    for (std::size_t i = 0; i < kStreamServices.size(); ++i) {
      segment(control(Action::DestinationService, static_cast<std::int64_t>(i)),
              {x + 3 + each * static_cast<float>(i), r.y + 55, each, 28}, kStreamServices[i].name,
              e.service == i);
    }
    field(control(Action::FieldDestinationName), {x, r.y + 98, w, 52}, e.name);
    field(control(Action::FieldEndpoint), {x, r.y + 158, w, 52}, e.endpoint);
    field(control(Action::FieldKey), {x, r.y + 218, w, 52}, e.key);

    text("Canvas", {x, r.y + 278, w, 16}, colors_.dim, kSmall);
    fill({x, r.y + 296, w, 34}, colors_.window, 8);
    const float half = (w - 6) / 2;
    for (std::size_t i = 0; i < kAllCanvases.size(); ++i) {
      const CanvasId c = kAllCanvases[i];
      segment(control(Action::DestinationCanvas, c),
              {x + 3 + half * static_cast<float>(i), r.y + 299, half, 28},
              canvas_label(c) + " " + e.canvas_sizes[canvas_index(c)], e.canvas == c);
    }
    paragraph(e.hint, {x, r.y + 342, w, 2 * kLine}, colors_.dim, kSmall, 2);

    const float by = r.bottom() - 18 - 34;
    button(control(Action::SaveDestination), {r.right() - 20 - 100, by, 100, 34}, e.save, Style::Primary);
    button(control(Action::CancelDestination), {r.right() - 20 - 100 - 10 - 100, by, 100, 34}, e.cancel);
    if (e.remove) button(control(Action::DeleteDestination), {x, by, 100, 34}, *e.remove, Style::Danger);
  }

  void preflight(float W, float H) {
    const auto& p = *v_.preflight;
    const float want = p.youtube ? 540 : 480;
    const float inner = std::min(want, W - 2 * kMargin) - 40 - 16;
    std::vector<float> heights;
    float body = 0;
    for (const auto& warning : p.warnings) {
      const auto lines = wrap(width_fn(kFont, false), warning, inner, 3).size();
      heights.push_back(kLine * static_cast<float>(lines) + 4);
      body += heights.back() + 8;
    }
    const Rect r = modal_panel(W, H, want, 54 + body + 66 + (p.youtube ? 272 : 0));
    text(p.title, {r.x + 20, r.y + 18, r.w - 40, 26}, colors_.text, 17, true);
    float y = r.y + 54;
    if (p.youtube) {
      const auto& d = *p.youtube;
      const float x = r.x + 20, w = r.w - 40;
      field(control(Action::FieldStreamTitle), {x, y, w, 52}, d.title);
      description_field(x, y + 64, w, d.description);
      visibility_picker(x, y + 180, w, d.visibility);
      const char* help = d.visibility == Visibility::Public ? "Anyone can find and watch this stream."
                         : d.visibility == Visibility::Unlisted ? "Anyone with the link can watch."
                         : "Only you and people you invite can watch.";
      text(d.error.empty() ? help : d.error, {x, y + 239, w, 20},
           d.error.empty() ? colors_.dim : colors_.bad, kSmall);
      y += 272;
    }
    for (std::size_t i = 0; i < p.warnings.size(); ++i) {
      fill({r.x + 20, y + 6, 6, 6}, colors_.warn, 3);
      paragraph(p.warnings[i], {r.x + 36, y, inner, heights[i]}, colors_.text, kFont, 3);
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
    text(d.title, {r.x + 20, r.y + 18, r.w - 40, 26}, colors_.text, 17, true);
    paragraph(d.body, {r.x + 20, r.y + 54, r.w - 40, 76}, colors_.dim, kFont, 3);
    const float by = r.bottom() - 20 - 36;
    Button keep = d.keep_open;
    Button stop = d.stop_and_close;
    stop.label = d.waiting ? "Stopping\xE2\x80\xA6" : stop.label;
    button(control(Action::StopOutputsAndClose), {r.right() - 20 - 160, by, 160, 36}, stop, Style::Danger);
    button(control(Action::KeepOpen), {r.right() - 20 - 160 - 10 - 170, by, 170, 36}, keep);
  }

  const FrameInputs& in_;
  const StudioView& v_;
  const theme::Palette& colors_;
  Frame frame_;
  std::string help_;
  std::vector<Hit> rects_;  // control rects by id, for anchoring overlays
};

}  // namespace

Frame build_frame(const FrameInputs& in) { return Builder(in).build(); }

}  // namespace obsunix::ui
