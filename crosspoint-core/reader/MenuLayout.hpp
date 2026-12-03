// SPDX-License-Identifier: MIT
// Q2 Pod's list geometry for Books' menus: its title bar, then rows of the
// theme's height (Q2Theme.hpp's uiMetrics) down to the bottom of the screen.
// Without a theme, eight 32 px rows and a 32 px strip for notices. One place
// for the painters and the touch mapping, so they cannot drift.
#pragma once
#include <algorithm>
#include <cmath>

#include "Q2Theme.hpp"

namespace books {
struct MenuLayout {
  static constexpr int kWidth = 375;
  static constexpr int kScreenH = 320;
  static int barH() { return uiMetrics().bar; }
  static int rowH() { return uiMetrics().row; }
  static int rows() { return (kScreenH - barH() - (uiThemed() ? 0 : 32)) / rowH(); }
  static int footerY() { return barH() + rows() * rowH(); }
  static int textX() { return uiThemed() ? uiMetrics().textX : 14; }  // label column
  static int valueRight() { return uiThemed() ? 352 : 340; }          // values end here

  // First visible item: the first screen until the selection passes its last
  // row, then the selection stays on the last row (as Books' lists did).
  static int first(int selected, int count) {
    if (count <= rows()) return 0;
    selected = std::clamp(selected, 0, count - 1);
    return std::clamp(selected - rows() + 1, 0, count - rows());
  }
  static int rowY(int row) { return barH() + row * rowH(); }
  // The item under y, or -1 above or below the rows, or past the last item.
  static int itemAt(int firstItem, int count, int y) {
    if (y < barH() || y >= footerY()) return -1;
    const int item = firstItem + (y - barH()) / rowH();
    return item < count ? item : -1;
  }
  // The Q2's glass rounds its corners. Q2 Pod's calibration (tools/ipod.py
  // CORNER_R, fitted to device photos): an 80 px radius, and text keeps 4 px
  // more (CORNER_SLACK). cornerInset(y): the width hidden at each end of row y.
  static constexpr int kCornerR = 80;
  static constexpr int kCornerSlack = 4;
  static int cornerInset(int y) {
    const int d = std::clamp(std::max(kCornerR - y, y - (kScreenH - kCornerR)), 0, kCornerR);
    return static_cast<int>(std::ceil(kCornerR - std::sqrt(double(kCornerR * kCornerR - d * d))));
  }
  // Side inset, slack included, for content spanning rows y to y + h.
  static int cornerX(int y, int h) { return std::max(cornerInset(y), cornerInset(y + h)) + kCornerSlack; }

  // Vertical offset that centres text of height h in a row.
  static int textTop(int rowTop, int h) { return rowTop + std::max(0, (rowH() - h) / 2); }
};
}  // namespace books
