#include "frame.hpp"

#include <algorithm>
#include <cmath>

#include "theme.hpp"

namespace obsunix::ui {
namespace {

using namespace theme;

constexpr float kMargin = 16;
constexpr float kGap = 12;
constexpr float kStatusH = 28;
constexpr float kPad = 14;
constexpr float kRadius = 10;
constexpr float kBottomH = 188;
constexpr float kLayoutBarH = 40;
constexpr float kFont = 13;
constexpr float kSmall = 12;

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
    const float right_w = std::clamp(W * 0.30f, 320.0f, 400.0f);
    const float left_w = std::max(0.0f, W - 2 * kMargin - kGap - right_w);
    const float right_x = kMargin + left_w + kGap;

    // Left column: layout selector, preview, sources and audio.
    layout_bar({kMargin, kMargin, left_w, kLayoutBarH});
    const float preview_y = kMargin + kLayoutBarH + kGap;
    const float preview_h = std::max(120.0f, content_h - kLayoutBarH - 2 * kGap - kBottomH);
    preview_card({kMargin, preview_y, left_w, preview_h});
    const float bottom_y = preview_y + preview_h + kGap;
    const float sources_w = std::floor((left_w - kGap) * 0.58f);
    sources_card({kMargin, bottom_y, sources_w, kBottomH});
    audio_card({kMargin + sources_w + kGap, bottom_y, left_w - sources_w - kGap, kBottomH});

    // Right column: recording, then the live stream.
    const float rec_h = 244;
    recording_card({right_x, kMargin, right_w, rec_h});
    const float stream_h = std::max(262.0f, content_h - rec_h - kGap);
    stream_card({right_x, kMargin + rec_h + kGap, right_w, stream_h});

    status_bar({0, H - kStatusH, W, kStatusH});

    // Overlays last so they sit on top; they are modal for hit testing.
    if (v_.menu) {
      menu();
    } else if (v_.dialog) {
      dialog(W, H);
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

  // ---- regions ----

  void layout_bar(Rect r) {
    fill(r, kSurface, kRadius);
    const float seg_w = (r.w - 8) / 3.0f;
    for (std::size_t i = 0; i < v_.layouts.size(); ++i) {
      const auto& l = v_.layouts[i];
      const ControlId id = control(Action::SetLayout, static_cast<int>(l.layout));
      const Rect seg{r.x + 4 + seg_w * static_cast<float>(i), r.y + 4, seg_w, r.h - 8};
      Color bg = l.selected ? kAccent : (hovered(id) ? kRaisedHover : kRaised.with_alpha(0));
      fill(seg, bg, 8);
      if (l.pending) stroke(seg, kAccent, 1.5f, 8);
      text(l.label + (l.pending ? "\xE2\x80\xA6" : ""), {seg.x + 8, seg.y, seg.w - 16, seg.h},
           l.selected ? kOnAccent : kText, kFont, true, TextAlign::Center);
      if (focused(id)) focus_ring(seg, 8);
      add_hit(id, seg);
    }
  }

  void preview_card(Rect r) {
    fill(r, kSurface, kRadius);
    const float caption_h = 30;
    const Rect pic{r.x + 6, r.y + 6, r.w - 12, r.h - 12 - caption_h};
    fill(pic, kPreviewBackdrop, 6);
    frame_.preview = pic;
    if (v_.preview.has_video && in_.preview_present) {
      frame_.ops.push_back(PreviewSurface{pic});
    } else if (v_.preview.has_video) {
      text("Waiting for the first frame\xE2\x80\xA6", {pic.x, pic.y + pic.h / 2 - 12, pic.w, 24}, kTextDim,
           16, true, TextAlign::Center);
    } else {
      text(v_.preview.empty_title, {pic.x + 16, pic.y + pic.h / 2 - 30, pic.w - 32, 28}, kText, 18, true,
           TextAlign::Center);
      text(v_.preview.empty_detail, {pic.x + 16, pic.y + pic.h / 2 + 2, pic.w - 32, 22}, kTextDim, kFont,
           false, TextAlign::Center);
    }
    text(v_.preview.caption, {r.x + kPad, r.bottom() - caption_h, r.w - 2 * kPad, caption_h}, kTextDim,
         kSmall);
    if (v_.notice) notice(pic);
  }

  void notice(Rect pic) {
    const Rect r{pic.x + 12, pic.y + 12, pic.w - 24, 34};
    const Color c = tone_color(v_.notice->tone);
    fill(r, rgb(0x2a2420, 240), 8);
    stroke(r, c, 1.5f, 8);
    const Rect close{r.right() - 30, r.y + 4, 26, 26};
    text(v_.notice->text, {r.x + 12, r.y, r.w - 52, r.h}, kText, kFont);
    const ControlId id = control(Action::DismissNotice);
    fill(close, hovered(id) ? kRaisedHover : kRaised, 6);
    text("\xC3\x97", close, kText, 16, true, TextAlign::Center);
    if (focused(id)) focus_ring(close, 6);
    add_hit(id, close);
  }

  void source_row(const SourceRow& s, Rect r) {
    const bool screen = s.slot == SourceSlot::Screen;
    const float btn_h = 28;
    const float remove_w = 66;
    const float choose_w = 80;
    const float buttons_w = choose_w + remove_w + 8;
    const Rect text_area{r.x, r.y, r.w - buttons_w - 10, r.h};

    const float title_w = tw(s.title, kSmall, true);
    text(s.title, {text_area.x, r.y, title_w + 2, 18}, kTextDim, kSmall, true);
    badge(text_area.x + title_w + 10 + std::min(tw(s.status.text, kSmall, true) + 26, text_area.w - title_w - 10),
          r.y - 1, s.status, text_area.w - title_w - 10);
    text(s.name, {text_area.x, r.y + 21, text_area.w, 22}, kText, 14, true);
    if (!s.detail.empty()) {
      text(s.detail, {text_area.x, r.y + 44, text_area.w, 18}, tone_color(s.detail_tone), kSmall);
    }

    const float by = r.y + 18;
    Button choose = s.choose;
    if (screen && choose.label.rfind("Share", 0) == 0) choose.label = "Share\xE2\x80\xA6";
    const auto cid = control(Action::ChooseSource, static_cast<int>(s.slot));
    const Rect crect{r.right() - buttons_w, by, choose_w, btn_h};
    button(cid, crect, choose);
    rects_.push_back({cid, crect});
    button(control(Action::RemoveSource, static_cast<int>(s.slot)),
           {r.right() - remove_w, by, remove_w, btn_h}, s.remove);
  }

  void sources_card(Rect r) {
    card(r, "SOURCES");
    const float row_h = 68;
    const float y0 = r.y + 34;
    source_row(v_.screen, {r.x + kPad, y0, r.w - 2 * kPad, row_h});
    fill({r.x + kPad, y0 + row_h + 2, r.w - 2 * kPad, 1}, kRaised);
    source_row(v_.camera, {r.x + kPad, y0 + row_h + 8, r.w - 2 * kPad, row_h});
  }

  void audio_card(Rect r) {
    card(r, "AUDIO MIXER");
    const auto& m = v_.mic;
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    float y = r.y + 32;

    text(m.device.name, {x, y, w, 22}, kText, 14, true);
    y += 26;

    // Status on the left, device buttons on the right.
    const float remove_w = 66, choose_w = 88;
    const float buttons_w = choose_w + remove_w + 6;
    const auto cid = control(Action::ChooseSource, static_cast<int>(SourceSlot::Microphone));
    const Rect crect{x + w - buttons_w, y, choose_w, 26};
    button(cid, crect, m.device.choose);
    rects_.push_back({cid, crect});
    button(control(Action::RemoveSource, static_cast<int>(SourceSlot::Microphone)),
           {x + w - remove_w, y, remove_w, 26}, m.device.remove);
    const float badge_max = w - buttons_w - 8;
    badge(x + std::min(tw(m.device.status.text, kSmall, true) + 26, badge_max), y + 3, m.device.status,
          badge_max);
    y += 30;
    if (!m.device.detail.empty()) {
      text(m.device.detail, {x, y, w, 16}, tone_color(m.device.detail_tone), kSmall);
      y += 18;
    }

    // Level meter.
    const Rect meter{x, y, w, 10};
    fill(meter, kRaised, 5);
    if (m.level && m.meter_live) {
      const float full = meter.w * *m.level;
      const float t1 = meter.w * 0.7f, t2 = meter.w * 0.9f;
      fill({meter.x, meter.y, std::min(full, t1), meter.h}, kGood, 5);
      if (full > t1) fill({meter.x + t1, meter.y, std::min(full, t2) - t1, meter.h}, kWarn);
      if (full > t2) fill({meter.x + t2, meter.y, full - t2, meter.h}, kBad);
    }
    y += 18;

    // Gain slider, value, mute.
    const float mute_w = 78, val_w = 50;
    const Rect slider{x + 4, y, w - mute_w - val_w - 20, 28};
    const ControlId gid = control(Action::MicGain);
    const float track_y = slider.y + slider.h / 2 - 3;
    fill({slider.x, track_y, slider.w, 6}, kRaised, 3);
    const float frac = std::clamp(m.gain / m.gain_max, 0.0f, 1.0f);
    fill({slider.x, track_y, slider.w * frac, 6}, m.gain_pending ? kAccentText : kAccent, 3);
    fill({slider.x + slider.w / m.gain_max - 0.5f, track_y - 3, 1, 12}, kTextDim);  // 100% tick
    const float tx = slider.x + slider.w * frac;
    fill({tx - 8, slider.y + slider.h / 2 - 8, 16, 16}, kText, 8);
    if (focused(gid)) focus_ring({slider.x - 8, slider.y, slider.w + 16, slider.h}, 8);
    add_hit(gid, {slider.x - 8, slider.y, slider.w + 16, slider.h});
    text(m.gain_text, {slider.right() + 12, y, val_w, 28}, m.gain_pending ? kAccentText : kText, kFont, true,
         TextAlign::Right);
    button(control(Action::ToggleMute), {x + w - mute_w, y, mute_w, 28}, m.mute);
  }

  void recording_card(Rect r) {
    card(r, "");
    const auto& o = v_.recording;
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    float y = r.y + 12;
    text(o.title, {x, y, 120, 22}, kText, 15, true);
    const float bw = tw(o.status.text, kSmall, true) + 26;
    badge(x + w, y + 1, o.status, w * 0.6f);
    if (!o.elapsed.empty()) {
      text(o.elapsed, {x + 100, y, w - 100 - bw - 8, 22}, kText, 15, true, TextAlign::Right);
    }
    y += 32;
    const float browse_width = o.choose_folder ? 100 : 0;
    field(control(Action::EditLocation), {x, y, w - browse_width, 52}, v_.location);
    if (o.choose_folder) {
      button(control(Action::ChooseRecordingFolder), {x + w - 92, y + 18, 92, 32}, *o.choose_folder);
    }
    y += 60;
    button(control(Action::ToggleRecording), {x, y, w, 38}, o.action,
           o.action.active || o.action.label.rfind("Stop", 0) == 0 ? Style::Danger : Style::Primary);
    y += 46;
    if (!o.detail.empty()) {
      y += paragraph(o.detail, {x, y, w, r.bottom() - y - 40}, tone_color(o.detail_tone), kSmall, 3) + 4;
    } else if (!o.hint.empty()) {
      text(o.hint, {x, y, w, 18}, kTextDim, kSmall);
    }
    if (o.show_open_folder) {
      button(control(Action::OpenFolder), {x, r.bottom() - kPad - 30, 130, 30}, o.open_folder);
    }
  }

  void stream_card(Rect r) {
    card(r, "");
    const auto& o = v_.stream;
    const float x = r.x + kPad;
    const float w = r.w - 2 * kPad;
    float y = r.y + 12;
    text(o.title, {x, y, 140, 22}, kText, 15, true);
    const float bw = tw(o.status.text, kSmall, true) + 26;
    badge(x + w, y + 1, o.status, w * 0.6f);
    if (!o.elapsed.empty()) {
      text(o.elapsed, {x + 120, y, w - 120 - bw - 8, 22}, kText, 15, true, TextAlign::Right);
    }
    y += 32;
    field(control(Action::EditEndpoint), {x, y, w, 52}, v_.endpoint);
    y += 60;
    field(control(Action::EditKey), {x, y, w, 52}, v_.key);
    y += 60;
    button(control(Action::ToggleStreaming), {x, y, w, 38}, o.action,
           o.action.label.rfind("Stop", 0) == 0 ? Style::Danger : Style::Primary);
    y += 46;
    if (!o.detail.empty()) {
      paragraph(o.detail, {x, y, w, r.bottom() - y - 10}, tone_color(o.detail_tone), kSmall, 4);
    } else if (!o.hint.empty()) {
      text(o.hint, {x, y, w, 18}, kTextDim, kSmall);
    }
  }

  void status_bar(Rect r) {
    fill(r, kSurface);
    const Color c = tone_color(v_.session.tone);
    fill({r.x + kMargin, r.y + 10, 8, 8}, c, 4);
    text(v_.session.text, {r.x + kMargin + 16, r.y, r.w / 2, r.h}, c, kSmall, true);
    text(v_.session_detail, {r.x + r.w / 2, r.y, r.w / 2 - kMargin, r.h}, kTextDim, kSmall, false,
         TextAlign::Right);
  }

  // ---- overlays ----

  void menu() {
    const auto& m = *v_.menu;
    const ControlId owner = control(Action::ChooseSource, static_cast<int>(m.slot));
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
      item(control(Action::PickMenuItem, static_cast<int>(i)), {r.x + 6, iy, r.w - 12, item_h - 2},
           (m.items[i].current ? "\xE2\x80\xA2 " : "") + m.items[i].label, m.items[i].current);
      iy += item_h;
    }
    item(control(Action::PickMenuItem, static_cast<int>(m.items.size())),
         {r.x + 6, iy, r.w - 12, item_h - 2}, m.refresh_label, false);
  }

  void item(ControlId id, Rect r, const std::string& label, bool current) {
    if (hovered(id) || focused(id)) fill(r, kRaisedHover, 6);
    text(label, {r.x + 10, r.y, r.w - 20, r.h}, current ? kAccentText : kText, kFont);
    if (focused(id)) stroke(r, kAccent, 2, 6);
    add_hit(id, r);
  }

  void dialog(float W, float H) {
    const auto& d = *v_.dialog;
    frame_.hits.clear();
    fill({0, 0, W, H}, {0, 0, 0, 170});
    const float w = std::min(480.0f, W - 2 * kMargin);
    const float h = 210;
    const Rect r{(W - w) / 2, (H - h) / 2, w, h};
    fill({r.x - 1, r.y - 1, r.w + 2, r.h + 2}, kBorder, kRadius + 1);
    fill(r, kSurface, kRadius);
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
