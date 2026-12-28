// SPDX-License-Identifier: MIT
#pragma once
// Cover Flow customization: a few bounded steps for the covers' size and
// spacing, their reflections and the animation. The defaults are the shelf's
// original geometry. Kept in cover-flow.conf; a value out of range is
// clamped, and an unreadable file means the defaults.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>

namespace books {
struct FlowLook {
  enum Setting {Size,Spacing,Reflection,Speed,Count};
  // Small/Default/Large, Narrow/Default/Wide, Off/Default/Strong,
  // Off/Slow/Default/Fast.
  static constexpr std::array<int,Count> limits{3,3,3,4};
  static constexpr std::array<int,Count> defaults{1,1,1,2};
  std::array<int,Count> choice=defaults;

  int artHeight() const {constexpr int v[]={112,132,142};return v[choice[Size]];}
  int artWidth() const {constexpr int v[]={122,144,155};return v[choice[Size]];}
  // The first neighbour's distance from the centre, then each further one's.
  // It grows with the covers, so a large one keeps clear of its neighbours.
  float side() const {
    constexpr float v[]={112.f,128.f,142.f},size[]={-10.f,0.f,8.f};
    return v[choice[Spacing]]+size[choice[Size]];
  }
  float step() const {constexpr float v[]={27.f,35.f,43.f};return v[choice[Spacing]];}
  int reflectionHeight() const {constexpr int v[]={0,32,44};return v[choice[Reflection]];}
  int reflectionOpacity() const {constexpr int v[]={0,90,150};return v[choice[Reflection]];}
  // Time constant of a move, in ms; 0 jumps.
  float settle() const {constexpr float v[]={0.f,95.f,55.f,28.f};return v[choice[Speed]];}

  static const char* name(int setting) {
    constexpr const char* v[]={"Cover size","Spacing","Reflections","Animation"};
    return v[setting];
  }
  const char* label(int setting) const {
    constexpr const char* v[Count][4]={{"Small","Default","Large",""},{"Narrow","Default","Wide",""},
        {"Off","Default","Strong",""},{"Off","Slow","Default","Fast"}};
    return v[setting][choice[setting]];
  }
  void next(int setting) {choice[setting]=(choice[setting]+1)%limits[setting];}
  bool operator==(const FlowLook& o) const {return choice==o.choice;}
};

inline FlowLook loadFlowLook(const std::string& path) {
  FlowLook look;
  FILE* f=std::fopen(path.c_str(),"rb");
  if(!f)return look;
  char magic[24]{};
  std::array<int,FlowLook::Count> read{};
  const int n=std::fscanf(f,"%23s %d %d %d %d",magic,&read[0],&read[1],&read[2],&read[3]);
  std::fclose(f);
  if(n!=5 || std::strcmp(magic,"BOOKS-COVERFLOW1")!=0)return look;
  for(int i=0;i<FlowLook::Count;++i)look.choice[i]=std::clamp(read[i],0,FlowLook::limits[i]-1);
  return look;
}
inline bool saveFlowLook(const std::string& path,const FlowLook& look) {
  const std::string tmp=path+".tmp";
  FILE* f=std::fopen(tmp.c_str(),"wb");
  if(!f)return false;
  const auto& c=look.choice;
  bool ok=std::fprintf(f,"BOOKS-COVERFLOW1 %d %d %d %d\n",c[0],c[1],c[2],c[3])>0;
  if(std::fflush(f)!=0)ok=false;
  if(ok && ::fsync(fileno(f))!=0)ok=false;
  if(std::fclose(f)!=0)ok=false;
  if(ok && std::rename(tmp.c_str(),path.c_str())==0)return true;
  std::remove(tmp.c_str());
  return false;
}
} // namespace books
