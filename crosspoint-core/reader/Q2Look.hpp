// SPDX-License-Identifier: MIT
#pragma once
// Q2 Pod's look for Books' own pages, read once from the settings Q2 Pod
// itself reads (systemConfigFile): the theme, its accent, Light Mode, Corners
// and the 24-hour clock, and the card theme Q2 Pod keeps beside them. A
// missing or malformed value is Q2 Pod's own default. Pop-ups have their own
// colours, from Q2_POPUP (Q2Theme.hpp).
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <string>

#include "UiLanguage.hpp"

namespace books {

struct Q2Look {
  enum Theme { Minimal, Classic, Modern, ClassicModern };
  int theme = Minimal;
  bool light = false;    // the light half
  bool rounded = true;   // Corners: the chosen row is a pill
  bool clock24 = true;
  uint32_t page = 0, ink = 0xffffff;
  uint32_t quiet = 0x8c8c8c, second = 0xaaaaaa;         // a caption; a row's second line
  uint32_t rest = 0x2c2c2e;                             // an unchosen key, a bar's empty part
  uint32_t bar = 0, barLine = 0;                        // the title bar, and its last row of pixels
  uint32_t pick = 0x424242, pickInk = 0xffffff;         // the chosen row
  uint32_t pickTop = 0x424242;                          // its first line: Modern's is lighter
  uint32_t pickQuiet = 0xaaaaaa;                        // its second line
  uint32_t lit = 0xd8d8d8, litInk = 0x1c1c1c;           // the chosen key, a bar's full part
  bool classic() const { return theme == Classic || theme == ClassicModern; }
};

namespace q2look {
inline int channel(uint32_t c, int shift) { return static_cast<int>(c >> shift & 255u); }
inline int luma(uint32_t c) { return (channel(c, 16) * 299 + channel(c, 8) * 587 + channel(c, 0) * 114) / 1000; }
inline bool neutral(uint32_t c) {
  const int r = channel(c, 16), g = channel(c, 8), b = channel(c, 0);
  return std::max({r, g, b}) - std::min({r, g, b}) <= 16;
}
// Light Mode's flip: a grey's black becomes the page and its white the ink.
inline uint32_t flip(uint32_t c, uint32_t page, uint32_t ink) {
  if (!neutral(c)) return c;
  uint32_t out = 0;
  for (int s = 0; s < 24; s += 8)
    out |= static_cast<uint32_t>(channel(page, s) + channel(c, s) * (channel(ink, s) - channel(page, s)) / 255) << s;
  return out;
}
inline uint32_t mix(uint32_t from, uint32_t to, int part, int whole) {
  uint32_t out = 0;
  for (int s = 0; s < 24; s += 8)
    out |= static_cast<uint32_t>((channel(from, s) * (whole - part) + channel(to, s) * part) / whole) << s;
  return out;
}
// c stepped toward black or white until its luminance is at most, or at least, limit/10000.
inline uint32_t readable(uint32_t c, uint32_t to, uint32_t limit) {
  for (;;) {
    uint32_t lum = 0;
    for (int k = 0; k < 3; ++k) {
      const uint32_t v = static_cast<uint32_t>(channel(c, 16 - 8 * k));
      constexpr uint32_t weight[] = {2126, 7152, 722};
      lum += weight[k] * (v * v * (1020 + v) / 1275);
    }
    if (to ? lum >= limit * 255 * 255 : lum <= limit * 255 * 255) return c;
    c = mix(c, to, 1, 16);
  }
}
// The number of |key|, 1 to 3 digits and below |count|; else |fallback|.
inline int value(const std::string& config, const char* section, const char* key, int count, int fallback) {
  const std::string text = readIniValue(config, section, key);
  if (text.empty() || text.size() > 3 || text.find_first_not_of("0123456789") != std::string::npos) return fallback;
  const int v = std::atoi(text.c_str());
  return v < count ? v : fallback;
}
// The colour when |line| is |verb| and six hex digits; else -1.
inline int64_t colour(const std::string& line, const char* verb) {
  const size_t n = std::strlen(verb);
  if (line.compare(0, n, verb) != 0 || line.size() != n + 6 ||
      line.find_first_not_of("0123456789abcdefABCDEF", n) != std::string::npos)
    return -1;
  return static_cast<int64_t>(std::strtoul(line.c_str() + n, nullptr, 16));
}
struct CardTheme {
  int64_t accent = -1, page = -1;
};
// Refused whole, as Q2 Pod does, unless it starts with "q2theme 1" and ends
// with "end".
inline CardTheme readCardTheme(const std::string& file) {
  FILE* f = std::fopen(file.c_str(), "rb");
  if (!f) return {};
  std::string text(16384, '\0');
  text.resize(std::fread(text.data(), 1, text.size(), f));
  std::fclose(f);
  if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
  CardTheme card;
  std::string last;
  for (size_t at = 0, n = 0; at < text.size(); ++n) {
    const size_t end = std::min(text.find('\n', at), text.size());
    std::string line = text.substr(at, end - at);
    at = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (n == 0 && line != "q2theme 1") return {};
    if (const auto c = colour(line, "accent #"); c >= 0) card.accent = c;
    if (const auto c = colour(line, "color bg #"); c >= 0) card.page = c;
    if (!line.empty()) last = line;
  }
  return last == "end" ? card : CardTheme{};
}
}  // namespace q2look

// |hour|: the local hour, for Light Mode's Auto.
inline Q2Look readQ2Look(const std::string& config, int hour) {
  using namespace q2look;
  Q2Look look;
  look.theme = value(config, "IPOD", "THEME", 4, Q2Look::Minimal);
  const bool classic = look.classic(), modern = look.theme == Q2Look::Modern;
  const int mode = value(config, "IPOD", "LIGHT", 3, 0);
  look.light = mode == 1 || (mode == 2 && hour >= 7 && hour < 19);
  look.rounded = !classic && value(config, "IPOD", "ROUNDED", 2, look.theme == Q2Look::Minimal) == 1;
  look.clock24 = value(config, "SYSSET", "TIME24H", 2, 1) == 1;

  // Each theme's own key offers some of them. The chosen row (Ivory's card,
  // Classic Blue's flat), its first line under Modern, and what is on under
  // Classic.
  struct Accent {
    uint32_t tone, line, on;
  };
  constexpr Accent accents[] = {
      {0x424242, 0x555555, 0xd8d8d8},  // Graphite
      {0xe8123f, 0xeb2f56, 0xff1448},  // Crimson
      {0x13838d, 0x30929b, 0x30929b},  // Tidal
      {0x8c732c, 0x9a8446, 0x9a8446},  // Champagne
      {0x2a6ad8, 0x447cdd, 0x447cdd},  // Cobalt
      {0xc45400, 0xcb681e, 0xcb681e},  // Tangerine
      {0x903868, 0x9d4f7a, 0x9d4f7a},  // Plum
      {0xeeeeec, 0xeeeeec, 0xd8d8d8},  // Ivory
      {0x647f34, 0x778e4c, 0x778e4c},  // Green
      {0x007dde, 0x007dde, 0x207cde},  // Classic Blue
      {0xffbbdd, 0xffbbdd, 0xffb6de},  // Pink
  };
  constexpr int ivory = 7, classicBlue = 9;
  const char* key = classic ? "CLASSIC_LIGHT_ACCENT" : modern ? "ACCENT" : "MINIMAL_ACCENT";
  const unsigned offered = classic ? 0x77f : modern ? 0x57f : 0x5ff;
  const int fallback = classic ? classicBlue : 0;
  int accent = value(config, "IPOD", key, static_cast<int>(std::size(accents)), fallback);
  if (!(offered >> accent & 1u)) accent = fallback;
  look.pick = accents[accent].tone;
  uint32_t line = accents[accent].line;

  CardTheme card;
  if (!classic) {
    const auto slash = config.find_last_of('/');
    card = readCardTheme((slash == std::string::npos ? "." : config.substr(0, slash)) + "/q2pod-theme");
  }
  if (card.page >= 0) look.light = luma(static_cast<uint32_t>(card.page)) >= 125;
  look.page = !look.light ? 0x000000 : classic ? 0xffffff : 0xf4f4f4;
  if (card.page >= 0)
    look.page = readable(static_cast<uint32_t>(card.page), look.light ? 0xffffff : 0, look.light ? 5830 : 700);
  if (card.accent >= 0) {
    look.pick = readable(static_cast<uint32_t>(card.accent), 0, 2900), accent = -1;
    line = mix(look.pick, 0xffffff, 12, 100);
  }
  look.ink = !look.light ? 0xffffff : classic ? 0x000000 : 0x161616;
  look.rest = card.page >= 0 ? flip(0x2c2c2c, look.page, look.ink) : look.light ? 0xe9e9ec : 0x2c2c2e;

  // A bright colour takes dark text, a grey the row's own ink, any other white.
  const bool bright = luma(look.pick) > 160;
  look.pickInk = bright ? 0x171717 : !classic && neutral(look.pick) ? look.ink : 0xffffff;
  look.lit = neutral(look.pick) ? flip(0xd8d8d8, look.page, look.ink) : look.pick;
  look.litInk = luma(look.lit) > 160 ? 0x1c1c1c : 0xffffff;
  if (classic) {
    // Pink is too pale on a light page.
    look.lit = flip(look.light && bright ? 0xc96396 : accents[accent].on, look.page, look.ink);
    look.litInk = luma(look.lit) > 160 ? 0x1c1c1c : 0xffffff;
    look.pickTop = look.pick;
    look.quiet = look.light ? 0x6b6d6b : 0x8a8a8a;
    look.second = look.light ? 0x6b6d6b : 0x949294;
    look.bar = look.light ? 0xcecbce : 0x1c1c1c;  // the middle of Q2 Pod's, flat
    look.barLine = look.light ? 0x5a595a : 0x333333;
    look.pickQuiet = look.pickInk;
    return look;
  }
  look.quiet = flip(modern ? 0xaaaaaa : 0x8c8c8c, look.page, look.ink);
  look.second = flip(0xaaaaaa, look.page, look.ink);
  look.bar = look.barLine = modern && look.light && card.page < 0 ? 0xdedede : look.page;
  look.pickQuiet = accent == ivory    ? flip(0x484848, look.page, look.ink)
                   : bright            ? look.pickInk
                   : neutral(look.pick) ? look.second
                                        : 0xaaaaaa;
  look.pick = flip(look.pick, look.page, look.ink);
  look.pickTop = modern ? flip(line, look.page, look.ink) : look.pick;
  if (accent == ivory) look.pickInk = flip(0x171717, look.page, look.ink);
  return look;
}

inline const Q2Look& q2Look() {
  static const Q2Look look = [] {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    return readQ2Look(systemConfigFile(), localtime_r(&now, &local) ? local.tm_hour : 0);
  }();
  return look;
}

}  // namespace books
