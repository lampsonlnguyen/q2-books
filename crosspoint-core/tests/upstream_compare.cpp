// SPDX-License-Identifier: MIT
// Prints a fingerprint of every page of an EPUB as the engine it is linked
// with draws it: the page's 1-bit canvas, in one built-in font and fixed
// settings. tools/compare_upstream.sh builds it twice, on Books' engine and
// on pristine CrossPoint, and compares the two.
//   upstream_compare BOOK [SPINE:PAGE OUT.pgm]
#include <Epub.h>
#include <Section.h>
#include <Page.h>
#include <ReaderRenderSpec.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <builtinFonts/notosans_12_regular.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

int main(int argc,char** argv) {
  if(argc!=2 && argc!=4)return 2;
  int wantSpine=-1,wantPage=-1;
  if(argc==4 && std::sscanf(argv[2],"%d:%d",&wantSpine,&wantPage)!=2)return 2;
  char temp[]="/tmp/books-compare-XXXXXX";
  const char* dir=mkdtemp(temp);
  if(!dir)return 2;
  auto epub=std::make_shared<Epub>(std::string(argv[1]),std::string(dir));
  if(!epub->load(true,false)) {std::puts("unreadable");return 3;}
  HalDisplay display;
  display.begin();
  GfxRenderer gfx(display);
  gfx.setOrientation(GfxRenderer::LandscapeCounterClockwise);
  gfx.begin();
  EpdFont body(&notosans_12_regular);
  gfx.insertFont(1,EpdFontFamily(12,&body));
  FontDecompressor decompressor;
  if(!decompressor.init())return 4;
  FontCacheManager cache(gfx.getFontMap(),gfx.getSdCardFonts(),gfx.getTtfFonts());
  cache.setFontDecompressor(&decompressor);
  gfx.setFontCacheManager(&cache);
  ReaderRenderSpec spec;
  spec.fontId=1;
  spec.viewportWidth=345;
  spec.viewportHeight=266;
  spec.embeddedStyle=true;
  spec.imageRendering=1;  // text and layout; the two decoders differ by design
  spec.hyphenationEnabled=std::getenv("COMPARE_HYPHENATION")!=nullptr;
  for(int spine=0;spine<epub->getSpineItemsCount();++spine) {
    Section section(epub,spine,gfx);
    if(!section.createSectionFile(spec)) {std::printf("%d failed\n",spine);continue;}
    for(int number=0;number<section.pageCount;++number) {
      const auto page=section.loadPage(number);
      if(!page) {std::printf("%d:%d missing\n",spine,number);continue;}
      gfx.clearScreen(0xff);
      page->render(gfx,1,14,16);
      const uint8_t* pixels=display.getFrameBuffer();
      uint64_t hash=14695981039346656037ull;
      for(size_t i=0;i<display.getBufferSize();++i)hash=(hash^pixels[i])*1099511628211ull;
      std::printf("%d:%d %016llx\n",spine,number,static_cast<unsigned long long>(hash));
      if(spine==wantSpine && number==wantPage) {
        FILE* f=std::fopen(argv[3],"wb");
        if(!f)return 5;
        std::fprintf(f,"P4\n%d %d\n",static_cast<int>(HalDisplay::DISPLAY_WIDTH_BYTES)*8,static_cast<int>(HalDisplay::DISPLAY_HEIGHT));
        for(size_t i=0;i<display.getBufferSize();++i)std::fputc(~pixels[i]&255,f);
        std::fclose(f);
      }
    }
  }
  return 0;
}
