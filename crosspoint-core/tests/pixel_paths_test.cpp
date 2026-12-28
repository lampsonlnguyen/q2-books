// SPDX-License-Identifier: MIT
// The per-pixel paths take shortcuts (blank bytes, stepped divisions, panel-row
// order). Each must give exactly what its plain definition, written out here,
// gives on random input.
#undef NDEBUG
#include "FlowRenderer.hpp"
#include "Q2Display.hpp"
#include "Q2Framebuffer.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <unistd.h>
#include <vector>

using books::Q2Display;
namespace flow=books::flow;
namespace {
constexpr int W=Q2Display::Width,H=Q2Display::Height;
std::mt19937 random32(20261224);
unsigned pick(unsigned n) {return random32()%n;}

void coverage() {
  const size_t bytes=Q2Display::RowBytes*H;
  std::vector<uint8_t> page(bytes),lsb(bytes),msb(bytes),alpha(W*H),expect(W*H),out(W*H),ink(bytes);
  for(int round=0;round<20;++round) {
    // Mostly blank, like a page of text.
    for(size_t i=0;i<bytes;++i) {
      page[i]=pick(3)?0xff:uint8_t(random32());
      lsb[i]=uint8_t(random32());msb[i]=uint8_t(random32());ink[i]=uint8_t(random32());
    }
    Q2Display::pageCoverage(page.data(),lsb.data(),msb.data(),alpha.data(),expect.data());
    for(int y=0;y<H;++y)for(int x=0;x<W;++x) {
      const unsigned on=1u-Q2Display::bitAt(page.data(),x,y);
      const size_t i=size_t(y)*W+x;
      assert(alpha[i]==Q2Display::planeAlpha(on,Q2Display::bitAt(lsb.data(),x,y),Q2Display::bitAt(msb.data(),x,y)));
      assert(expect[i]==(on?Q2Display::kExpectInk:Q2Display::kExpectPaper));
    }
    for(size_t i=0;i<alpha.size();++i){alpha[i]=uint8_t(random32());expect[i]=uint8_t(pick(3));}
    Q2Display::computeAlpha(ink.data(),alpha.data(),expect.data(),out.data());
    for(int y=0;y<H;++y)for(int x=0;x<W;++x) {
      const size_t i=size_t(y)*W+x;
      const unsigned now=Q2Display::bitAt(ink.data(),x,y);
      const bool applies=expect[i]!=Q2Display::kExpectNone && now==(expect[i]==Q2Display::kExpectInk?1u:0u);
      assert(out[i]==(applies?alpha[i]:uint8_t(now*255u)));
    }
  }
}

void baseColours() {
  std::vector<uint8_t> bw(Q2Display::RowBytes*H),alpha(W*H);
  std::vector<uint32_t> frame(W*H);
  for(int round=0;round<8;++round) {
    for(auto& b:bw)b=pick(3)?0:uint8_t(random32());
    for(auto& a:alpha)a=pick(8)?0:uint8_t(random32());
    const uint8_t* levels=round&1?alpha.data():nullptr;
    const uint32_t ink=random32()&0xffffffu,paper=random32()&0xffffffu;
    assert(Q2Display::presentThemed(bw.data(),bw.size(),frame.data(),frame.size(),ink,paper,nullptr,0,levels));
    for(int y=0;y<H;++y)for(int x=0;x<W;++x)
      assert(frame[size_t(y)*W+x]==Q2Display::blend(paper,ink,Q2Display::level(bw.data(),levels,x,y)));
  }
}

void rotation() {
  std::vector<uint32_t> source(W*H);
  for(auto& p:source)p=random32();
  for(const size_t stride:{size_t(H*4),size_t(H*4+64)}) {
    std::vector<uint8_t> panel(stride*W,0xa5);
    assert(books::Q2Framebuffer::rotateARGB(source.data(),source.size(),panel.data(),panel.size(),stride));
    for(int y=0;y<H;++y)for(int x=0;x<W;++x) {
      uint32_t pixel;
      std::memcpy(&pixel,panel.data()+size_t(x)*stride+size_t(H-1-y)*4,4);
      assert(pixel==source[size_t(y)*W+x]);
    }
    for(int row=0;row<W;++row)for(size_t i=H*4;i<stride;++i)assert(panel[row*stride+i]==0xa5);
  }
}

// flow::draw as defined: each pixel projected, sampled and mixed on its own.
void referenceDraw(uint32_t* frame,const books::FlowCover& cover,float distance,uint32_t paper) {
  const float t=std::abs(distance);
  const unsigned brightness=unsigned(256.f-std::min(t,2.f)*64.f);
  const unsigned fade=t>3.f?unsigned((flow::reach-t)*512.f):256u;
  for(int x=0;x<flow::width;++x) {
    flow::Column c{};
    if(!flow::project(cover,distance,x,c))continue;
    const int end=c.y+c.h,reflection=std::max(1,c.h*32/books::FlowLook{}.artHeight());
    for(int y=std::max(flow::top,c.y);y<std::min(flow::bottom,end+reflection);++y) {
      auto& pixel=frame[y*flow::width+x];
      if(y<end) {
        const unsigned sy=unsigned((y-c.y)*cover.height/c.h);
        pixel=flow::mix(pixel,flow::mix(0,flow::rgb(cover.pixels[sy*cover.width+c.source]),brightness),fade);
      } else {
        const unsigned sy=cover.height-1-unsigned((y-end)*cover.height/c.h);
        const unsigned opacity=unsigned((reflection-(y-end))*90/reflection)*brightness*fade/65536u;
        pixel=flow::mix(pixel,flow::mix(paper,flow::rgb(cover.pixels[sy*cover.width+c.source]),brightness),opacity);
      }
    }
  }
}
void coverFlow() {
  for(int round=0;round<600;++round) {
    books::FlowCover cover;
    cover.width=1+pick(books::FlowCover::maxWidth);cover.height=1+pick(books::FlowCover::maxHeight);
    cover.pixels.resize(size_t(cover.width)*cover.height);
    for(auto& p:cover.pixels)p=uint16_t(random32());
    std::vector<uint32_t> a(flow::width*flow::height);
    for(auto& p:a)p=0xff000000u|random32();
    auto b=a;
    const float distance=round%4==0?float(int(pick(9))-4):(float(pick(8000))-4000.f)/1000.f;
    if(std::abs(distance)>=flow::reach) {
      flow::draw(a.data(),cover,distance,0x123456);
      assert(a==b);
      continue;
    }
    flow::draw(a.data(),cover,distance,0x123456);
    referenceDraw(b.data(),cover,distance,0x123456);
    assert(a==b);
  }
}

// A cover cache counts as current exactly when it would load.
void coverCache() {
  char dir[]="/tmp/books-pixel-XXXXXX";
  assert(::mkdtemp(dir));
  ::setenv("BOOKS_STATE_DIR",dir,1);
  const std::string book=std::string(dir)+"/a.epub",file=books::flowCoverFile(book);
  const auto write=[](const std::string& path,const std::string& text) {
    FILE* f=std::fopen(path.c_str(),"wb");assert(f);
    std::fwrite(text.data(),1,text.size(),f);std::fclose(f);
  };
  write(book,"book");
  books::FlowCover cover,loaded;
  cover.width=31;cover.height=47;cover.pixels.resize(31*47);
  for(auto& p:cover.pixels)p=uint16_t(random32());
  assert(!books::flowCoverCurrent(book) && !books::loadFlowCover(book,loaded));
  assert(books::saveFlowCover(book,cover) && books::flowCoverCurrent(book));
  assert(books::loadFlowCover(book,loaded) && loaded.pixels==cover.pixels && loaded.width==31 && loaded.height==47);
  std::string text;
  FILE* f=std::fopen(file.c_str(),"rb");
  for(int c;(c=std::fgetc(f))!=EOF;)text.push_back(char(c));
  std::fclose(f);
  for(const auto& bad:{text.substr(0,text.size()-1),text+"x",text.substr(0,8),std::string(),"X"+text}) {
    write(file,bad);
    assert(!books::flowCoverCurrent(book) && !books::loadFlowCover(book,loaded));
  }
  write(file,text);
  assert(books::flowCoverCurrent(book));
  write(book,"changed book");
  assert(!books::flowCoverCurrent(book) && !books::loadFlowCover(book,loaded));
  ::unlink(file.c_str());::unlink(book.c_str());::rmdir(dir);
}
}
int main() {
  coverage();baseColours();rotation();coverFlow();coverCache();
  std::puts("Books pixel paths match their definitions: PASS");
}
