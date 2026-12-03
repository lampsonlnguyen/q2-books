// SPDX-License-Identifier: MIT
#pragma once
// Q2 Pod's look for Books. Its pages (bars, rows, keys, captions) are painted
// in the theme's own colours, which Q2Look reads from Q2 Pod's settings. Its
// pop-ups are painted in Q2_POPUP, the pop-up colours Q2 Pod starts a card
// game with (docs/librespot.md in q2-pod):
//   "<style> <box> <frame> <title> <text> <pick> <pick_text>" RRGGBB each,
// as drawn, Light Mode included; style classic adds the rows of its title
// strip and band, which Books paints flat, in Q2Look's colours.
//   classic  paper panel, a title strip, a band on the chosen row
//   modern   dark panel, accent bar on the chosen row
//   minimal  dark panel, a dot beside the chosen row, capitals
// Without the variable (older firmware, tests) the app keeps its own look.
// BOOKS_THEME (same format) overrides it, for tests and screenshots.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "HalDisplay.h"
#include "Q2Look.hpp"
#include "UnicodeCase.hpp"

namespace books {

struct UiTheme {
  enum class Style { None, Classic, Modern, Minimal };
  Style style = Style::None;
  uint32_t box = 0xffffff, frame = 0, title = 0, text = 0, pick = 0, pickText = 0xffffff;
  bool active() const { return style != Style::None; }
};

inline UiTheme parseUiTheme(const char* spec) {
  UiTheme t;
  if (!spec || !*spec) return t;
  char style[16] = {};
  unsigned c[6] = {};
  if (std::sscanf(spec, "%15s %x %x %x %x %x %x", style, &c[0], &c[1], &c[2], &c[3], &c[4], &c[5]) != 7)
    return t;
  for (unsigned v : c)
    if (v > 0xffffff) return t;
  if (!std::strcmp(style, "classic")) t.style = UiTheme::Style::Classic;
  else if (!std::strcmp(style, "modern")) t.style = UiTheme::Style::Modern;
  else if (!std::strcmp(style, "minimal")) t.style = UiTheme::Style::Minimal;
  else return t;
  t.box = c[0], t.frame = c[1], t.title = c[2], t.text = c[3], t.pick = c[4], t.pickText = c[5];
  return t;
}

inline const UiTheme& uiTheme() {
  static const UiTheme theme = [] {
    const char* test = std::getenv("BOOKS_THEME");
    return parseUiTheme(test && *test ? test : std::getenv("Q2_POPUP"));
  }();
  return theme;
}

}  // namespace books
#include "UiText.hpp"
namespace books {
inline bool uiThemed() { return uiTheme().active(); }
inline bool uiClassic() { return uiThemed() && q2Look().classic(); }
// Q2 Pod's row face: Classic's own, else (and with no theme) stock regular.
inline UiText::Face uiTextFace() { return uiClassic() ? UiText::Face::Classic : UiText::Face::Regular; }

// Q2 Pod's sizes for the theme (assets/themes/*/theme.xml): the title bar, a
// row, a row with a second line, where a row's text starts, and the px of a
// row's text, its second line and the bar's title. No theme: Books' own.
struct UiMetrics {
  int bar, row, tall, textX, rowPx, detailPx, barPx;
};
inline const UiMetrics& uiMetrics() {
  static const UiMetrics none{32, 32, 47, 22, 22, 14, 19}, classic{26, 32, 52, 22, 27, 17, 21},
      list{30, 48, 64, 38, 20, 16, 20};
  return !uiThemed() ? none : uiClassic() ? classic : list;
}

// The face of text at |px|: a second line is stock regular in every theme.
inline UiText& uiFace(int px) {
  return uiClassic() && px <= uiMetrics().detailPx ? UiText::of(UiText::Face::Regular) : UiText::instance();
}

// A page's colours.
inline void applyThemePalette(HalDisplay& display) {
  if (uiThemed()) display.setPalette(q2Look().ink, q2Look().page);
}
inline HalDisplay::ColorZone uiZone(int x, int y, int w, int h, uint32_t ink, uint32_t paper, int radius = 0) {
  HalDisplay::ColorZone z;
  z.x = static_cast<int16_t>(x), z.y = static_cast<int16_t>(y), z.w = static_cast<int16_t>(w),
  z.h = static_cast<int16_t>(h), z.radius = static_cast<uint8_t>(radius), z.ink = ink, z.paper = paper;
  return z;
}
// A caption in the theme's quiet colour (its text already drawn).
inline void paintQuiet(HalDisplay& display, int x, int y, int w, int h) {
  if (uiThemed()) display.addZone(uiZone(x, y, w, h, q2Look().quiet, q2Look().page));
}
// A row's second line.
inline void paintSecond(HalDisplay& display, int x, int y, int w, int h) {
  if (uiThemed()) display.addZone(uiZone(x, y, w, h, q2Look().second, q2Look().page));
}
// The chosen row's second line, over its paintSelection.
inline void paintPickQuiet(HalDisplay& display, int x, int y, int w, int h) {
  if (uiThemed()) display.addZone(uiZone(x, y, w, h, q2Look().pickQuiet, q2Look().pick));
}
// A stroked line through |points| (x, y pairs), smooth as text.
inline void drawStroke(const HalDisplay& display, const float (*points)[2], int count, float width) {
  float x0 = points[0][0], x1 = x0, y0 = points[0][1], y1 = y0;
  for (int i = 1; i < count; ++i) {
    x0 = std::min(x0, points[i][0]), x1 = std::max(x1, points[i][0]);
    y0 = std::min(y0, points[i][1]), y1 = std::max(y1, points[i][1]);
  }
  const int left = static_cast<int>(x0 - width), top = static_cast<int>(y0 - width);
  for (int y = top; y <= y1 + width; ++y)
    for (int x = left; x <= x1 + width; ++x) {
      float nearest = 1e9f;
      for (int i = 0; i + 1 < count; ++i) {
        const float ax = points[i][0], ay = points[i][1], dx = points[i + 1][0] - ax, dy = points[i + 1][1] - ay;
        const float px = x + .5f - ax, py = y + .5f - ay;
        const float t = std::clamp((px * dx + py * dy) / (dx * dx + dy * dy), 0.f, 1.f);
        nearest = std::min(nearest, std::hypot(px - t * dx, py - t * dy));
      }
      const uint8_t a = static_cast<uint8_t>(255.f * std::clamp(width / 2 + .5f - nearest, 0.f, 1.f));
      if (a) display.drawCoverage(x, y, 1, 1, &a, 1);
    }
}
// Q2 Pod's chevron, pointing right (way 1) or left (-1).
inline void drawArrow(const HalDisplay& display, float cx, float cy, int way) {
  const float reach = uiClassic() ? 5.5f : 8.f, half = way * reach / 2;
  const float points[][2] = {{cx - half, cy - reach}, {cx + half, cy}, {cx - half, cy + reach}};
  drawStroke(display, points, 3, uiClassic() ? 3.4f : 1.8f);
}
// The one on a row that opens a page: thin on every such row, or
// Classic's bold one on the chosen row alone.
inline void drawChevron(const HalDisplay& display, int y, int h, bool chosen) {
  if (!uiThemed() || (uiClassic() && !chosen)) return;
  drawArrow(display, uiClassic() ? 322.25f : 326.5f, y + h / 2.f, 1);
}
// Q2 Pod's tick on the row in use.
inline void drawTick(const HalDisplay& display, int y, int h) {
  const float cy = y + h / 2.f;
  const float points[][2] = {{319.f, cy}, {324.f, cy + 5}, {333.f, cy - 5}};
  drawStroke(display, points, 3, 2.f);
}

inline void xorRect(HalDisplay& display, int x, int y, int w, int h) {
  uint8_t* fb = display.getFrameBuffer();
  if (!fb) return;
  for (int py = y < 0 ? 0 : y; py < y + h && py < HalDisplay::DISPLAY_HEIGHT; ++py)
    for (int px = x < 0 ? 0 : x; px < x + w && px < HalDisplay::DISPLAY_WIDTH; ++px)
      fb[py * HalDisplay::DISPLAY_WIDTH_BYTES + px / 8] ^= static_cast<uint8_t>(0x80u >> (px & 7));
}

// The chosen row (its text already drawn as ink on paper): edge to edge, or a
// pill with Corners round, its first line lighter under Modern. Without a
// theme: inverted, as before.
inline void paintSelection(HalDisplay& display, int x, int y, int w, int h) {
  if (!uiThemed()) return xorRect(display, x, y, w, h);
  const auto& look = q2Look();
  const int radius = look.rounded ? h / 2 : 0;
  x = look.rounded ? 6 : 0, w = HalDisplay::DISPLAY_WIDTH - 2 * x;
  display.addZone(uiZone(x, y, w, h, look.pickInk, look.pick, radius));
  if (look.pickTop != look.pick) display.addZone(uiZone(x + radius, y, w - 2 * radius, 1, look.pickInk, look.pickTop));
}
// The chosen tile of a grid: Minimal's card is 2 px in, with Corners' corners.
inline void paintTile(HalDisplay& display, int x, int y, int w, int h) {
  if (!uiThemed()) return xorRect(display, x, y, w, h);
  const auto& look = q2Look();
  const int in = look.theme == Q2Look::Minimal ? 2 : 0;
  display.addZone(uiZone(x + in, y + in, w - 2 * in, h - 2 * in, look.pickInk, look.pick, in && look.rounded ? 6 : 0));
  if (look.pickTop != look.pick) display.addZone(uiZone(x, y, w, 1, look.pickInk, look.pickTop));
}

// A highlighted word on the page: the theme's accent behind it; without a
// theme, inverted.
inline void paintHighlight(HalDisplay& display, int x, int y, int w, int h) {
  const auto& t = uiTheme();
  // Past the zone budget (a page full of highlights): inverted, still visible.
  if (!t.active() || display.zoneCount() >= HalDisplay::kMaxZones - 8) return xorRect(display, x, y, w, h);
  // Minimal's dot is white, as its text
  display.addZone(uiZone(x, y, w, h, t.pickText != t.pick ? t.pickText : t.box, t.pick, 3));
}

// The title bar, flat. Without a theme: inverted, as before.
inline void paintBar(HalDisplay& display, int x, int y, int w, int h) {
  if (!uiThemed()) return xorRect(display, x, y, w, h);
  const auto& look = q2Look();
  display.addZone(uiZone(x, y, w, h, look.ink, look.bar));
  display.addZone(uiZone(x, y + h - 1, w, 1, look.barLine, look.barLine));
}

// The bar's title, centred and clear of the rounded corners, in the bar's
// face: Modern's bold. False when the faces lack a character of it.
inline bool drawBarTitle(HalDisplay& display, const std::string& title, int barH) {
  auto& ui = UiText::of(uiThemed() && q2Look().theme == Q2Look::Modern ? UiText::Face::Bold : uiTextFace());
  if (!ui.available() || !ui.drawable(title)) return false;
  const int px = uiMetrics().barPx;
  const std::string name = ui.fit(title, px, 260);
  const int width = ui.width(name, px), x = (HalDisplay::DISPLAY_WIDTH - width) / 2;
  ui.draw(display, x, (barH - ui.lineHeight(px)) / 2, name, px, x + width);
  return true;
}

// A keypad key, at rest or the wheel's, or (|radius| 8) a field. Without a
// theme: inverted, as before.
inline void paintKey(HalDisplay& display, int x, int y, int w, int h, bool on = false, int radius = 10) {
  if (!uiThemed()) return xorRect(display, x, y, w, h);
  const auto& look = q2Look();
  display.addZone(uiZone(x, y, w, h, on ? look.litInk : look.ink, on ? look.lit : look.rest, radius));
}

// A keypad key in Q2 Pod's look: its label in the middle. False, with nothing
// drawn, without a theme or when the faces lack a character.
inline bool drawKey(HalDisplay& display, int x, int y, int w, int h, const std::string& label, bool on) {
  auto& ui = uiClassic() ? UiText::instance() : UiText::of(UiText::Face::Bold);
  if (!uiThemed() || !ui.available() || !ui.drawable(label)) return false;
  int px = uiMetrics().barPx;
  while (px > 13 && ui.width(label, px) > w - 6) --px;
  const std::string text = ui.fit(label, px, w - 6);
  ui.draw(display, x + (w - ui.width(text, px)) / 2, y + (h - ui.lineHeight(px)) / 2, text, px, x + w);
  paintKey(display, x, y, w, h, on);
  return true;
}

// How far along: a flat bar, |filled| of its |w| pixels in the accent.
inline void paintProgress(HalDisplay& display, int x, int y, int w, int h, int filled) {
  if (!uiThemed()) return;
  const auto& look = q2Look();
  display.addZone(uiZone(x, y, w, h, look.rest, look.rest, h / 2));
  if (filled > 0) display.addZone(uiZone(x, y, std::max(filled, h), h, look.lit, look.lit, h / 2));
}

// Q2 Pod's scroll bar: which |shown| of |total| rows, from |first|, the list
// from |top| to |bottom| shows.
inline void paintScroll(HalDisplay& display, int first, int shown, int total, int top,
                        int bottom = HalDisplay::DISPLAY_HEIGHT) {
  if (!uiThemed() || total <= shown) return;
  const auto& look = q2Look();
  if (look.classic()) top = std::max(top, 59), bottom = std::min(bottom, 261);  // clear of the glass's corners
  const int height = bottom - top;
  const int thumb = std::max(look.classic() ? 16 : 24, height * shown / total);
  const int y = top + (height - thumb) * first / (total - shown);
  const uint32_t c = look.classic() ? (look.light ? 0x8f98a8 : 0x6e7380) : q2look::flip(0x808080, look.page, look.ink);
  if (look.classic()) display.addZone(uiZone(369, y, 4, thumb, c, c, 2));
  else display.addZone(uiZone(366, y, 8, thumb, c, c));
}

// A notice over the page, and its covers, as Q2 Pod's toast. A hint that
// stays goes at the page's foot (|y|), off what it is about.
inline void paintToast(HalDisplay& display, const std::string& notice, int y = 138) {
  auto& ui = UiText::instance();
  if (!uiThemed() || !ui.available() || !ui.drawable(notice)) return;
  constexpr int px = 22, step = 24;
  auto lines = ui.wrap(notice, px, 287);
  if (lines.size() > 3) lines.resize(3), lines[2] = ui.fit(lines[2] + " \u2026", px, 287);
  int w = 44;
  for (const auto& line : lines) w = std::max(w, ui.width(line, px) + 44);
  const int x = (HalDisplay::DISPLAY_WIDTH - w) / 2, h = static_cast<int>(lines.size()) * step + 15;
  const auto& look = q2Look();
  display.clearRect(x, y, w, h);
  for (size_t i = 0; i < lines.size(); ++i) {
    const int width = ui.width(lines[i], px), left = (HalDisplay::DISPLAY_WIDTH - width) / 2;
    ui.draw(display, left, y + 8 + static_cast<int>(i) * step + (step - ui.lineHeight(px)) / 2, lines[i], px, left + width);
  }
  const uint32_t paper = look.light ? look.page : 0, ink = look.light ? look.ink : 0xffffff;
  auto zone = uiZone(x, y, w, h, ink, q2look::flip(0x2b2b2b, paper, ink), 12);
  zone.over = true;
  display.addZone(zone);
}

// Q2 Pod's pop-up (the popup() its games had): a title, |body| px of text,
// then rows, in the middle of the dimmed page.
struct PopupBox {
  static constexpr int kRow = 32;
  int x = 0, y = 0, w = 0, h = 0, first = 0, rows = 0;  // first: the first row's y
  int rowY(int row) const { return first + row * kRow; }
  // The row tapped, or -1.
  int rowAt(int px, int py) const {
    return px < x || px >= x + w || py < first || py >= rowY(rows) ? -1 : (py - first) / kRow;
  }
};
inline PopupBox popupBox(int rows, int body = 0, int w = 281) {
  const bool classic = uiTheme().style == UiTheme::Style::Classic;
  PopupBox box;
  const int top = PopupBox::kRow + (classic ? 1 : 6) + body;
  box.w = w, box.rows = rows;
  box.h = top + rows * PopupBox::kRow + (classic && rows ? 0 : 8);
  box.x = (HalDisplay::DISPLAY_WIDTH - box.w) / 2, box.y = (HalDisplay::DISPLAY_HEIGHT - box.h) / 2;
  box.first = box.y + top;
  return box;
}
// The panel, with nothing in it, and |chosen|'s bar, band or dot.
// |dotX|: where Minimal's is.
inline void paintPopup(HalDisplay& display, const PopupBox& box, int chosen, int dotX = 76) {
  const auto& t = uiTheme();
  const int x = box.x, y = box.y, w = box.w, h = box.h, row = box.rowY(std::max(0, chosen));
  display.clearRect(x - 1, y - 1, w + 2, h + 2);
  if (!t.active()) {
    xorRect(display, x, y, w, h);
    display.clearRect(x + 2, y + 2, w - 4, h - 4);
    return;
  }
  auto dim = uiZone(0, 0, HalDisplay::DISPLAY_WIDTH, HalDisplay::DISPLAY_HEIGHT, 0, 0);
  dim.dim = true;
  display.addZone(dim);
  if (t.style == UiTheme::Style::Classic) {  // a line around, a title strip
    const auto& look = q2Look();
    constexpr int r = 12;
    display.addZone(uiZone(x - 1, y - 1, w + 2, h + 2, t.frame, t.frame, r + 1));
    display.addZone(uiZone(x, y, w, h, t.title, t.box, r));
    auto strip = uiZone(x, y, w, PopupBox::kRow, t.title, look.bar, r);
    strip.corners = 1;
    display.addZone(strip);
    display.addZone(uiZone(x, y + PopupBox::kRow, w, 1, t.frame, t.frame));
    if (chosen < 0) return;
    auto band = uiZone(x, row, w, PopupBox::kRow, look.pickInk, look.pick, chosen + 1 == box.rows ? r : 0);
    band.corners = 2;
    return display.addZone(band);
  }
  const bool modern = t.style == UiTheme::Style::Modern;
  const int r = modern ? 12 : 6;
  display.addZone(uiZone(x, y, w, h, t.frame, t.frame, r));
  display.addZone(uiZone(x + 2, y + 2, w - 4, h - 4, t.title, t.box, r - 2));
  if (chosen < 0) return;
  display.addZone(uiZone(x + 2, box.first, w - 4, box.rows * PopupBox::kRow, t.text, t.box));
  if (modern) return display.addZone(uiZone(x + 10, row + 1, w - 20, PopupBox::kRow - 2, t.pickText, t.pick, 6));
  display.addZone(uiZone(x + 2, row, w - 4, PopupBox::kRow, t.title, t.box));
  display.addZone(uiZone(x + dotX, row + 13, 6, 6, t.pick, t.pick, 3));
}
// A pop-up's title or row, centred in (x, w) or from x: smaller when it is
// too long. False when the faces lack a character of it.
inline bool drawPopupText(HalDisplay& display, std::string text, int x, int y, int w, bool centred, int px) {
  auto& ui = UiText::instance();
  if (!ui.available() || !ui.drawable(text)) return false;
  const bool caps = uiTheme().style == UiTheme::Style::Minimal;
  if (caps) text = utf8Upper(text);
  const int track = caps ? 2 : 0;
  while (px > 15 && ui.width(text, px, track) > w) --px;
  text = ui.fit(text, px, w, track);
  if (centred) x += (w - ui.width(text, px, track)) / 2;
  ui.draw(display, x, y + (PopupBox::kRow - ui.lineHeight(px)) / 2, text, px, x + w, track);
  return true;
}

}  // namespace books
