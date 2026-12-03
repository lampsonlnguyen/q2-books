// SPDX-License-Identifier: MIT
#pragma once
// Q2 Pod's look for Books. Its pages (bars, rows, keys, captions) are painted
// in the theme's own colours, which Q2Look reads from Q2 Pod's settings. Its
// pop-ups are painted in Q2_POPUP, the pop-up colours Q2 Pod starts a card
// game with (docs/librespot.md in q2-pod):
//   "<style> <box> <frame> <title> <text> <pick> <pick_text>" RRGGBB each,
// as drawn, Light Mode included; style classic adds 32 colours for the title
// strip's rows and 32 for the chosen row's band, which Books paints flat.
//   classic  paper panel, flat band on the chosen row
//   modern   dark panel, accent bar on the chosen row
//   minimal  dark panel, a dot beside the chosen row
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

namespace books {

struct UiTheme {
  enum class Style { None, Classic, Modern, Minimal };
  Style style = Style::None;
  uint32_t box = 0xffffff, frame = 0, title = 0, text = 0, pick = 0, pickText = 0xffffff;
  std::vector<uint32_t> bar, band;  // Classic: 32 rows each
  bool active() const { return style != Style::None; }
};

inline UiTheme parseUiTheme(const char* spec) {
  UiTheme t;
  if (!spec || !*spec) return t;
  char style[16] = {};
  unsigned c[6] = {};
  int used = 0;
  if (std::sscanf(spec, "%15s %x %x %x %x %x %x%n", style, &c[0], &c[1], &c[2], &c[3], &c[4], &c[5], &used) != 7)
    return t;
  for (unsigned v : c)
    if (v > 0xffffff) return t;
  if (!std::strcmp(style, "classic")) t.style = UiTheme::Style::Classic;
  else if (!std::strcmp(style, "modern")) t.style = UiTheme::Style::Modern;
  else if (!std::strcmp(style, "minimal")) t.style = UiTheme::Style::Minimal;
  else return t;
  t.box = c[0], t.frame = c[1], t.title = c[2], t.text = c[3], t.pick = c[4], t.pickText = c[5];
  if (t.style == UiTheme::Style::Classic) {
    const char* p = spec + used;
    std::vector<uint32_t> rows;
    unsigned v = 0;
    int n = 0;
    while (rows.size() < 64 && std::sscanf(p, " %x%n", &v, &n) == 1 && v <= 0xffffff) {
      rows.push_back(v);
      p += n;
    }
    if (rows.size() == 64) {  // "more fields may follow": ignore them
      t.bar.assign(rows.begin(), rows.begin() + 32);
      t.band.assign(rows.begin() + 32, rows.end());
    } else {  // a classic theme without its stops: flat colours
      t.bar.assign(1, t.box);
      t.band.assign(1, t.pick);
    }
  }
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

// The chosen row or key (its text already drawn as ink on paper). A row is
// the theme's: edge to edge, or a pill with Corners round. Without a theme:
// inverted, as before.
inline void paintSelection(HalDisplay& display, int x, int y, int w, int h) {
  if (!uiThemed()) return xorRect(display, x, y, w, h);
  const auto& look = q2Look();
  if (w < 200) display.addZone(uiZone(x, y, w, h, look.litInk, look.lit, 6));  // a key
  else if (look.rounded) display.addZone(uiZone(6, y, HalDisplay::DISPLAY_WIDTH - 12, h, look.pickInk, look.pick, h / 2));
  else display.addZone(uiZone(0, y, HalDisplay::DISPLAY_WIDTH, h, look.pickInk, look.pick));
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

// A keypad key. Without a theme: inverted, as before.
inline void paintKey(HalDisplay& display, int x, int y, int w, int h) {
  if (!uiThemed()) return xorRect(display, x, y, w, h);
  display.addZone(uiZone(x, y, w, h, q2Look().ink, q2Look().rest, 6));
}

// How far along: a flat bar, |filled| of its |w| pixels in the accent.
inline void paintProgress(HalDisplay& display, int x, int y, int w, int h, int filled) {
  if (!uiThemed()) return;
  const auto& look = q2Look();
  display.addZone(uiZone(x, y, w, h, look.rest, look.rest, h / 2));
  if (filled > 0) display.addZone(uiZone(x, y, std::max(filled, h), h, look.lit, look.lit, h / 2));
}

// Q2 Pod's scroll bar: which |shown| of |total| rows, from |first|, the list
// from |top| down shows.
inline void paintScroll(HalDisplay& display, int first, int shown, int total, int top) {
  if (!uiThemed() || total <= shown) return;
  const auto& look = q2Look();
  const int height = HalDisplay::DISPLAY_HEIGHT - top, thumb = std::max(24, height * shown / total);
  const int y = top + (height - thumb) * first / (total - shown);
  const uint32_t c = look.classic() ? (look.light ? 0x8f98a8 : 0x5f6673) : q2look::flip(0x808080, look.page, look.ink);
  if (look.classic()) display.addZone(uiZone(369, y, 4, thumb, c, c, 2));
  else display.addZone(uiZone(366, y, 8, thumb, c, c));
}

// A notice over the page, as Q2 Pod's toast; lower where a cover would hide it.
inline void paintToast(HalDisplay& display, const std::string& notice, int y = 138) {
  auto& ui = UiText::instance();
  if (!uiThemed() || !ui.available() || !ui.drawable(notice)) return;
  constexpr int px = 22, h = 39;
  const std::string text = ui.fit(notice, px, 270);
  const int w = ui.width(text, px) + 44, x = (HalDisplay::DISPLAY_WIDTH - w) / 2;
  const auto& look = q2Look();
  display.clearRect(x, y, w, h);
  ui.draw(display, x + 22, y + (h - ui.lineHeight(px)) / 2, text, px, x + w);
  const uint32_t paper = look.light ? look.page : 0, ink = look.light ? look.ink : 0xffffff;
  display.addZone(uiZone(x, y, w, h, ink, q2look::flip(0x2b2b2b, paper, ink), 12));
}

// A pop-up's panel over the page under it, and its frame.
inline void paintPanel(HalDisplay& display, int x, int y, int w, int h, int thickness) {
  const auto& t = uiTheme();
  if (!t.active()) return;
  display.addZone(uiZone(x, y, w, h, t.frame, t.frame));
  display.addZone(uiZone(x + thickness, y + thickness, w - 2 * thickness, h - 2 * thickness, t.title, t.box));
}
// A pop-up's chosen row: a bar, or Minimal's dot before it.
inline void paintPopupRow(HalDisplay& display, int x, int y, int w, int h) {
  const auto& t = uiTheme();
  if (!t.active()) return xorRect(display, x, y, w, h);
  if (t.style != UiTheme::Style::Minimal) return display.addZone(uiZone(x, y, w, h, t.pickText, t.pick));
  if (w < 100)  // too small for a dot beside it, so a light chip
    return display.addZone(uiZone(x, y, w, h, t.box, t.pick, 4));
  const int d = h >= 20 ? 8 : 6;
  display.addZone(uiZone(x > d + 2 ? x - d - 1 : x + 1, y + (h - d) / 2, d, d, t.pick, t.pick, d / 2));
}

}  // namespace books
