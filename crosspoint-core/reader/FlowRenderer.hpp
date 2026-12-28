// SPDX-License-Identifier: MIT
#pragma once
// Book-specific projection: firmware-style shared horizon and fading reflection,
// with aspect-preserving portrait artwork inspired by CrossInk's Lyra carousel.
#include "FlowCover.hpp"
#include "FlowLook.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace books {
namespace flow {
constexpr int width=375,height=320,top=76,bottom=240;
constexpr float reach=3.5f,eye=256.f;
inline uint32_t rgb(uint16_t p) {
  unsigned r=(p>>11)&31,g=(p>>5)&63,b=p&31;
  return ((r*255/31)<<16)|((g*255/63)<<8)|(b*255/31);
}
inline uint32_t mix(uint32_t a,uint32_t b,unsigned opacity) {
  opacity=std::min(256u,opacity);
  uint32_t out=0xff000000u;
  for(unsigned shift=0;shift<24;shift+=8)
    out|=((((a>>shift)&255u)*(256-opacity)+((b>>shift)&255u)*opacity)>>8)<<shift;
  return out;
}
struct Column {int source, y, h;};
// One cover at one distance: what all of its columns share.
struct Projection {
  bool visible=false;
  float c=0,s=0,center=0,depth=0,sign=1,w=1,h=1;
  int coverWidth=0,horizon=0;
  Projection(const FlowCover& cover,float distance,const FlowLook& look={}) {
    if(!cover.valid()||!std::isfinite(distance)||std::abs(distance)>=reach)return;
    const float t=std::abs(distance),turn=std::min(t,1.f);
    const float angle=turn*1.57079632679f;
    c=std::cos(angle);s=std::sin(angle);
    center=look.side()*turn+look.step()*(t-turn);depth=eye+77.f*turn;
    sign=distance<0?-1.f:1.f;
    const float scale=std::min(float(look.artHeight())/cover.height,float(look.artWidth())/cover.width);
    w=cover.width*scale;h=cover.height*scale;
    coverWidth=int(cover.width);
    // Smaller covers stay centred in the band; larger ones start at its top.
    horizon=top+std::max(FlowLook{}.artHeight(),look.artHeight())*64/100;
    visible=true;
  }
  bool column(int x,Column& col) const {
    if(!visible)return false;
    const float dx=(x+.5f-width*.5f)*sign;
    const float denominator=eye*c+dx*s;
    if(denominator<=.001f)return false;
    const float u=(dx*depth-eye*center)/denominator;
    const float sample=.5f+sign*u/w;
    const float z=depth-u*s;
    if(sample<0||sample>=1||z<=1)return false;
    col.source=std::min(coverWidth-1,int(sample*coverWidth));
    col.h=std::max(1,int(h*eye/z+.5f));
    col.y=horizon-col.h*64/100;
    return true;
  }
};
inline bool project(const FlowCover& cover,float distance,int x,Column& col,const FlowLook& look={}) {
  return Projection(cover,distance,look).column(x,col);
}
inline bool hit(const FlowCover& cover,float distance,int x,int y,const FlowLook& look={}) {
  Column c{};
  return x>=0&&x<width&&project(cover,distance,x,c,look)&&y>=c.y&&y<c.y+c.h;
}
// Draw farthest covers first, then the center. Only the shelf band is touched.
inline void draw(uint32_t* frame,const FlowCover& cover,float distance,uint32_t paper,
                 const FlowLook& look={}) {
  if(!frame||!cover.valid()||!std::isfinite(distance)||std::abs(distance)>=reach)return;
  const float t=std::abs(distance);
  const unsigned brightness=unsigned(256.f-std::min(t,2.f)*64.f);
  const unsigned fade=t>3.f?unsigned((reach-t)*512.f):256u;
  const Projection projection(cover,distance,look);
  const int mirror=look.reflectionHeight(),shine=look.reflectionOpacity(),artHeight=look.artHeight();
  bool drawn=false;
  for(int x=0;x<width;++x) {
    Column c{};
    if(!projection.column(x,c)) {
      if(drawn)break;  // a cover's columns are contiguous
      continue;
    }
    drawn=true;
    const int end=c.y+c.h;
    // The source row, (y-c.y)*height/c.h, stepped without a division a pixel.
    const int start=std::max(top,c.y);
    unsigned sy=unsigned(start-c.y)*cover.height/unsigned(c.h);
    unsigned rest=unsigned(start-c.y)*cover.height%unsigned(c.h);
    for(int y=start;y<std::min(bottom,end);++y) {
      auto& pixel=frame[y*width+x];
      const uint16_t source=cover.pixels[sy*cover.width+c.source];
      // The centre cover is opaque and unshaded: its pixel as it is.
      const uint32_t lit=brightness==256?0xff000000u|rgb(source):mix(0,rgb(source),brightness);
      pixel=fade==256?lit:mix(pixel,lit,fade);
      rest+=cover.height;
      while(rest>=unsigned(c.h)) {rest-=unsigned(c.h);++sy;}
    }
    if(!mirror)continue;
    const int reflection=std::max(1,c.h*mirror/artHeight);
    for(int y=std::max(top,end);y<std::min(bottom,end+reflection);++y) {
      const unsigned sy=cover.height-1-unsigned((y-end)*cover.height/c.h);
      const unsigned opacity=unsigned((reflection-(y-end))*shine/reflection)*brightness*fade/65536u;
      auto& pixel=frame[y*width+x];
      pixel=mix(pixel,mix(paper,rgb(cover.pixels[sy*cover.width+c.source]),brightness),opacity);
    }
  }
}
} // namespace flow
} // namespace books
