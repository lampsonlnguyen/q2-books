// Q2 Pod theme colours: Q2_POPUP parsing (the three styles, bad input), the
// look read from Q2 Pod's settings (themes, accents, Light Mode, a card theme,
// bad files), a pop-up's rows and the zoned present (base palette, zone
// colours, rounded corners, dimming).
#include <cassert>
#include <cstdio>
#include <string>
#include <unistd.h>
#include <vector>

#include "Q2Display.hpp"
#include "Q2Look.hpp"
#include "Q2Theme.hpp"

static std::string dir;
static void write(const char* name, const std::string& text) {
  FILE* f = std::fopen((dir + "/" + name).c_str(), "wb");
  assert(f);
  assert(std::fwrite(text.data(), 1, text.size(), f) == text.size());
  std::fclose(f);
}
static books::Q2Look look(const std::string& ipod, int hour = 12, const std::string& rest = "") {
  write("config.ini", "[OTHER]\nTHEME=2\n[IPOD]\n" + ipod + rest);
  return books::readQ2Look(dir + "/config.ini", hour);
}
static void testLook() {
  char made[] = "/tmp/books-look-XXXXXX";
  assert(::mkdtemp(made));
  dir = made;
  // No file, and a value Q2 Pod wouldn't take: its defaults, Minimal dark in Graphite.
  auto l = books::readQ2Look(dir + "/none.ini", 12);
  assert(l.theme == 0 && !l.light && l.rounded && l.clock24);
  assert(l.page == 0 && l.ink == 0xffffff && l.quiet == 0x8c8c8c && l.pick == 0x424242 && l.pickInk == 0xffffff);
  for (const char* bad : {"THEME=4\n", "THEME=0002\n", "THEME=2x\n", "THEME=-1\n", "THEME=\n"}) assert(look(bad).theme == 0);
  assert(look("THEME=2\n", 12, "[SYSSET]\nTIME24H=0\n").theme == 2);
  assert(!look("THEME=2\n", 12, "[SYSSET]\nTIME24H=0\n").clock24 && look("TIME24H=0\n").clock24);

  // Each theme's page, bar, corners and chosen row, dark and light.
  l = look("THEME=0\nLIGHT=1\n");
  assert(l.light && l.page == 0xf4f4f4 && l.ink == 0x161616 && l.bar == 0xf4f4f4 && l.pick == 0xbbbbbb && l.pickInk == 0x161616);
  l = look("THEME=2\nACCENT=4\n");
  assert(!l.classic() && !l.rounded && l.page == 0 && l.bar == 0 && l.pick == 0x2a6ad8 && l.pickInk == 0xffffff);
  assert(look("THEME=2\nROUNDED=1\n").rounded && !look("THEME=0\nROUNDED=0\n").rounded);
  l = look("THEME=2\nACCENT=4\nLIGHT=1\n");
  assert(l.page == 0xf4f4f4 && l.bar == 0xdedede && l.pick == 0x2a6ad8 && l.pickTop == 0x447cdd);
  for (const char* theme : {"THEME=1\n", "THEME=3\n"}) {
    l = look(theme);
    assert(l.classic() && !l.rounded && l.page == 0 && l.bar == 0x1c1c1c && l.barLine == 0x333333 && l.pick == 0x007dde);
    l = look(std::string(theme) + "LIGHT=1\nROUNDED=1\n");
    assert(!l.rounded && l.page == 0xffffff && l.ink == 0 && l.bar == 0xcecbce && l.pick == 0x007dde && l.pickInk == 0xffffff);
    l = look(std::string(theme) + "CLASSIC_LIGHT_ACCENT=0\nLIGHT=1\n");
    assert(l.pick == 0x424242 && l.pickInk == 0xffffff);  // Classic's band is the same in both halves
  }

  // Auto is light from 07:00 to 18:59.
  for (int hour = 0; hour < 24; ++hour) assert(look("LIGHT=2\n", hour).light == (hour >= 7 && hour <= 18));
  assert(!look("LIGHT=3\n").light);

  // Accents: every one, each theme's own key, and one a theme doesn't offer is its default.
  const uint32_t accents[] = {0x424242, 0xe8123f, 0x13838d, 0x8c732c, 0x2a6ad8, 0xc45400,
                              0x903868, 0xeeeeec, 0x647f34, 0x2a6ad8, 0xffbbdd};
  for (int a = 0; a < 11; ++a) {
    const std::string n = "=" + std::to_string(a) + "\n";
    assert(look("THEME=0\nMINIMAL_ACCENT" + n).pick == accents[a == 9 ? 0 : a]);
    assert(look("THEME=2\nACCENT" + n).pick == accents[a == 9 || a == 7 ? 0 : a]);
    assert(look("THEME=1\nCLASSIC_LIGHT_ACCENT" + n).pick == (a == 9 || a == 7 ? 0x007dde : accents[a]));
    assert(look("THEME=2\nMINIMAL_ACCENT" + n).pick == 0x424242);
  }
  assert(look("THEME=2\nACCENT=11\n").pick == 0x424242);
  l = look("THEME=2\nACCENT=10\n");  // Pink: dark text on it
  assert(l.pickInk == 0x171717 && l.pickQuiet == 0x171717 && l.lit == 0xffbbdd && l.litInk == 0x1c1c1c);
  l = look("MINIMAL_ACCENT=7\n");  // Ivory too, its second line lighter
  assert(l.pickInk == 0x171717 && l.pickQuiet == 0x484848);
  // The chosen row's second line: grey, flipped with a grey row; the row's ink on Classic's band.
  assert(look("").pickQuiet == 0xaaaaaa && look("LIGHT=1\n").pickQuiet == 0x606060);
  assert(look("THEME=2\nACCENT=4\nLIGHT=1\n").pickQuiet == 0xaaaaaa && look("THEME=1\n").pickQuiet == 0xffffff);
  l = look("");
  assert(l.lit == 0xd8d8d8 && l.litInk == 0x1c1c1c);  // a grey accent's key is silver
  assert(l.rest == 0x2c2c2e && look("LIGHT=1\n").rest == 0xe9e9ec);
  assert(l.pickTop == l.pick);                        // the lighter first line is Modern's
  // Classic's: Classic Blue's own, a grey accent's silver, flipped in Light Mode, Pink's deeper tone there.
  assert(look("THEME=1\n").lit == 0x207cde && look("THEME=1\n").pickTop == 0x007dde);
  assert(look("THEME=3\nCLASSIC_LIGHT_ACCENT=1\n").lit == 0xff1448);
  assert(look("THEME=1\nCLASSIC_LIGHT_ACCENT=0\n").lit == 0xd8d8d8);
  l = look("THEME=1\nCLASSIC_LIGHT_ACCENT=0\nLIGHT=1\n");
  assert(l.lit == 0x272727 && l.litInk == 0xffffff);
  l = look("THEME=1\nCLASSIC_LIGHT_ACCENT=10\nLIGHT=1\n");
  assert(l.pick == 0xffbbdd && l.pickInk == 0x171717 && l.lit == 0xc96396 && l.litInk == 0xffffff);
  assert(look("THEME=1\nCLASSIC_LIGHT_ACCENT=10\n").lit == 0xffb6de);
  // A row's second line, and a caption.
  assert(look("").second == 0xaaaaaa && look("").quiet == 0x8c8c8c && look("LIGHT=1\n").second == 0x606060);
  assert(look("THEME=1\n").quiet == 0x8a8a8a && look("THEME=1\n").second == 0x949294 && look("THEME=1\nLIGHT=1\n").second == 0x6b6d6b);

  // A card theme, under Minimal and Modern.
  const std::string aubergine = "q2theme 1\nname Aubergine\naccent #c04a8a\ncolor bg #1e1226\nend\n";
  write("q2pod-theme", aubergine);
  for (const char* theme : {"THEME=0\n", "THEME=2\nLIGHT=1\n"}) {
    l = look(theme);
    assert(!l.light && l.page == 0x1e1226 && l.bar == 0x1e1226 && l.ink == 0xffffff && l.pick == 0xc04a8a && l.pickInk == 0xffffff);
    assert(l.second == 0xb4b0b6 && l.rest == 0x443a4b);
  }
  assert(look("THEME=1\n").page == 0 && look("THEME=3\n").pick == 0x007dde);
  write("q2pod-theme", "\xef\xbb\xbfq2theme 1\r\naccent #C04A8A\r\naccent #nothex\r\ncolor bg #ffffff\r\nend\r\n\r\n");
  l = look("THEME=2\n");
  assert(l.light && l.page == 0xffffff && l.ink == 0x161616 && l.pick == 0xc04a8a);
  // A page too pale for white text or too dark for black is stepped until it
  // isn't; a colour is hex digits.
  write("q2pod-theme", "q2theme 1\ncolor bg #606060\nend\n");
  l = look("THEME=2\n");
  assert(!l.light && l.page < 0x606060 && l.page > 0x303030);
  write("q2pod-theme", "q2theme 1\ncolor bg #808080\nend\n");
  l = look("THEME=2\n");
  assert(l.light && l.page > 0xc0c0c0 && l.page < 0xd8d8d8);
  write("q2pod-theme", "q2theme 1\ncolor bg #12345g\nend\n");
  assert(look("THEME=2\n").page == 0);
  write("q2pod-theme", "q2theme 1\nend");
  assert(look("THEME=2\nACCENT=4\n").pick == 0x2a6ad8);
  // Cut short, or not a theme: refused whole.
  for (const std::string& bad : {aubergine.substr(0, aubergine.size() - 4), "q2theme 2" + aubergine.substr(9),
                                 "name x\n" + aubergine, aubergine + "more\n", std::string("\0", 1) + aubergine, std::string()}) {
    write("q2pod-theme", bad);
    assert(look("THEME=2\nACCENT=4\n").page == 0 && look("THEME=2\nACCENT=4\n").pick == 0x2a6ad8);
  }
  for (const char* name : {"/config.ini", "/q2pod-theme"}) ::unlink((dir + name).c_str());
  ::rmdir(dir.c_str());
}

int main() {
  testLook();
  using books::UiTheme;
  assert(!books::parseUiTheme(nullptr).active());
  assert(!books::parseUiTheme("").active());
  assert(!books::parseUiTheme("neon 000000 111111 222222 333333 444444 555555").active());
  assert(!books::parseUiTheme("modern 000000 111111").active());
  auto m = books::parseUiTheme("modern 1c1c1c 3a3a3a ffffff aaaaaa 0a84ff ffffff extra fields");
  assert(m.style == UiTheme::Style::Modern && m.box == 0x1c1c1c && m.pick == 0x0a84ff && m.pickText == 0xffffff);
  auto n = books::parseUiTheme("minimal 000000 4a4a4a ffffff 8e8e93 ffffff ffffff");
  assert(n.style == UiTheme::Style::Minimal && n.text == 0x8e8e93);
  // Classic's strip and band colours after the six are left alone, and may be cut short.
  for (const char* more : {"", " cecbce cecbce 0081de"}) {
    auto c = books::parseUiTheme((std::string("classic ffffff 5a595a 000000 000000 0080de ffffff") + more).c_str());
    assert(c.style == UiTheme::Style::Classic && c.frame == 0x5a595a && c.pickText == 0xffffff);
  }
  assert(!books::parseUiTheme("classic 1000000 5a595a 000000 000000 0080de ffffff").active());

  // A pop-up: where its rows are, and the row tapped.
  const auto box = books::popupBox(5);  // no theme: as Modern's
  assert(box.x == 47 && box.w == 281 && box.h == 32 + 6 + 5 * 32 + 8 && box.y == (320 - box.h) / 2);
  for (int row = 0; row < 5; ++row) {
    assert(box.rowAt(47, box.rowY(row)) == row && box.rowAt(327, box.rowY(row) + 31) == row);
    assert(box.rowAt(46, box.rowY(row)) == -1 && box.rowAt(328, box.rowY(row)) == -1);
  }
  assert(box.rowAt(187, box.rowY(0) - 1) == -1 && box.rowAt(187, box.rowY(5)) == -1);
  assert(books::popupBox(3, 72).rowY(0) == books::popupBox(3, 72).y + 38 + 72);
  assert(books::popupBox(0, 60, 331).x == 22 && books::popupBox(0, 60, 331).rowAt(187, 160) == -1);

  // Present: a 1-bit canvas with ink at (0,0) and (40,40).
  constexpr int W = books::Q2Display::Width, H = books::Q2Display::Height, RB = (W + 7) / 8;
  std::vector<uint8_t> bw(RB * H, 0);
  bw[0] |= 0x80;
  bw[40 * RB + 5] |= 0x80;  // x 40
  std::vector<uint32_t> fb(W * H);
  books::Q2Display::Zone zones[3] = {
      {30, 30, 40, 40, 10, 3, 0xff0000, 0x00ff00, false},     // round
      {0, 100, 40, 40, 10, 2, 0x0000ff, 0x123456, false},     // round at its bottom alone
      {0, 200, 10, 20, 0, 3, 0, 0, true},                     // dimmed
  };
  assert(books::Q2Display::presentThemed(bw.data(), bw.size(), fb.data(), fb.size(), 0x000000, 0xffffff, zones, 3));
  assert(fb[0] == 0xff000000u);                     // base ink
  assert(fb[1] == 0xffffffffu);                     // base paper
  assert(fb[40 * W + 40] == 0xffff0000u);           // zone ink
  assert(fb[50 * W + 50] == 0xff00ff00u);           // zone paper
  const uint32_t edge = fb[32 * W + 33];            // the corner's edge: part zone, part base
  assert(edge != 0xff00ff00u && edge != 0xffffffffu && (edge & 0xff00u) == 0xff00u);
  assert(fb[30 * W + 30] == 0xffffffffu);           // outside the rounded corner: base
  assert(fb[100 * W + 0] == 0xff123456u && fb[139 * W + 0] == 0xffffffffu);
  assert(fb[200 * W + 0] == 0xff7f7f7fu && fb[220 * W + 0] == 0xffffffffu);
  // One zone again, over what was painted after it: a toast on a cover.
  fb[50 * W + 50] = fb[30 * W + 30] = 0xff336699u;
  books::Q2Display::paintZone(bw.data(), fb.data(), zones[0], nullptr);
  assert(fb[50 * W + 50] == 0xff00ff00u && fb[30 * W + 30] == 0xff336699u);
  std::puts("Books Q2 Pod theme: PASS");
  return 0;
}
