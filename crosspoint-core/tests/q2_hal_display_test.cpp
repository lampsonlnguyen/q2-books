#include <HalDisplay.h>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>
int main() {
  HalDisplay display;
  display.begin();
  static_assert(HalDisplay::DISPLAY_WIDTH == 375);
  static_assert(HalDisplay::DISPLAY_HEIGHT == 320);
  static_assert(HalDisplay::DISPLAY_WIDTH_BYTES == 47);
  assert(display.getFrameBuffer() != nullptr);
  assert(display.getBufferSize() == 47 * 320);
  display.clearScreen();
  assert(display.getFrameBuffer()[0] == 0xff);
  const uint8_t bitmap[] = {0x7f}; // black ink top-left, white elsewhere
  display.drawImage(bitmap, 0, 0, 8, 1);
  assert(display.getFrameBuffer()[0] == 0x7f);
  uint32_t bytes=0;
  uint8_t* loan=display.lendFrameBufferStorage(&bytes);
  assert(loan != nullptr && bytes == display.getBufferSize());
  assert(display.lendFrameBufferStorage(nullptr) == nullptr);
  display.returnFrameBufferStorage();
  assert(display.getFrameBuffer()[0] == 0xff);

  // EPUB image rasterization must clip at the 375px logical canvas edge
  // without corrupting padding or a neighboring row.
  const uint8_t solidInk[] = {0x00};
  display.drawImage(solidInk, 372, 0, 8, 1);
  assert(display.getFrameBuffer()[46] == 0xf1);
  assert(display.getFrameBuffer()[47] == 0xff);
  display.clearScreen();
  display.drawImage(solidInk, 374, 319, 8, 2);
  assert(display.getFrameBuffer()[(319 * 47) + 46] == 0xfd);

  // Non-byte-aligned placement preserves the adjacent background pixels.
  display.clearScreen();
  const uint8_t checkered[] = {0xaa};
  display.drawImage(checkered, 5, 2, 8, 1);
  assert(display.getFrameBuffer()[2 * 47] == 0xfd);
  assert(display.getFrameBuffer()[2 * 47 + 1] == 0x57);

  // A zone that goes over the covers: painted again on the composed frame.
  std::vector<uint32_t> frame(HalDisplay::PIXELS);
  display.clearScreen();
  display.setPalette(0xffffff, 0x000000);
  HalDisplay::ColorZone under, over;
  under.x = 10, under.y = 10, under.w = 4, under.h = 4, under.paper = 0x112233;
  over.x = 20, over.y = 10, over.w = 4, over.h = 4, over.paper = 0x445566, over.over = true;
  display.addZone(under);
  display.addZone(over);
  assert(display.composeColorFrame(frame.data(), frame.size()));
  const size_t at = 11 * HalDisplay::DISPLAY_WIDTH;
  assert((frame[at + 11] & 0xffffff) == 0x112233 && (frame[at + 21] & 0xffffff) == 0x445566);
  std::fill(frame.begin(), frame.end(), 0xffabcdefu);  // a cover
  display.composeOver(frame.data());
  assert(frame[at + 11] == 0xffabcdefu && (frame[at + 21] & 0xffffff) == 0x445566);
  return 0;
}
