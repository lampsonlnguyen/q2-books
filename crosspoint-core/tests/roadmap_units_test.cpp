// SPDX-License-Identifier: MIT
// Cover Flow's look, the reading pace, JSON answers and the chapter text map.
#include "ChapterText.hpp"
#include "FlowRenderer.hpp"
#include "JsonLite.hpp"
#include "KavitaHighlights.hpp"
#include "ReadingStatistics.hpp"
#include <cassert>
#include <cstdlib>
#include <random>
#include <unistd.h>

using namespace books;

static void flowLook(const std::string& dir) {
  const std::string path=dir+"/cover-flow.conf";
  assert(loadFlowLook(path)==FlowLook{});
  FlowLook look;
  for(int i=0;i<FlowLook::Count;++i) {
    look.next(i);
    assert(saveFlowLook(path,look) && loadFlowLook(path)==look);
  }
  const auto put=[&](const char* text) {FILE* f=std::fopen(path.c_str(),"wb");assert(f);std::fputs(text,f);std::fclose(f);};
  put("BOOKS-COVERFLOW1 99 -5 2 2147483647\n");
  const auto clamped=loadFlowLook(path);
  assert((clamped.choice==std::array<int,4>{2,0,2,3}));
  for(const char* bad:{"","BOOKS-COVERFLOW1 1 1","BOOKS-COVERFLOW2 0 0 0 0\n","BOOKS-COVERFLOW1 a b c d\n"}) {
    put(bad);
    assert(loadFlowLook(path)==FlowLook{});
  }
  unlink(path.c_str());

  // Every look, over every position: inside the band, and hit where drawn.
  std::vector<uint8_t> white(300*450*3,255);
  FlowCover portrait,square;
  assert(makeFlowCover(white.data(),300*450*3,300,450,portrait) && makeFlowCover(white.data(),300*300*3,300,300,square));
  constexpr uint32_t paper=0xff102030u;
  std::vector<uint32_t> frame(flow::width*flow::height);
  for(int size=0;size<3;++size)for(int gap=0;gap<3;++gap)for(int mirror=0;mirror<3;++mirror) {
    FlowLook at;at.choice={size,gap,mirror,2};
    for(const auto* cover:{&portrait,&square})for(float d=-3.75f;d<=3.75f;d+=.125f) {
      std::fill(frame.begin(),frame.end(),paper);
      flow::draw(frame.data(),*cover,d,paper&0xffffff,at);
      for(int y=0;y<flow::height;++y)for(int x=0;x<flow::width;++x) {
        const bool painted=frame[size_t(y)*flow::width+x]!=paper;
        assert(!painted || (y>=flow::top && y<flow::bottom));
        if(!mirror && painted)assert(flow::hit(*cover,d,x,y,at));
      }
      if(d==0)assert(flow::hit(*cover,d,flow::width/2,flow::top+80,at));
    }
    // The centre cover's edge never passes its settled neighbour's middle.
    int right=0,near=flow::width;
    for(int x=0;x<flow::width;++x) {
      if(flow::hit(portrait,0,x,flow::top+80,at))right=x;
      if(flow::hit(portrait,1,x,flow::top+80,at))near=std::min(near,x);
    }
    assert(near<flow::width && near>flow::width/2 && right>flow::width/2);
  }
}

static void pace(const std::string& dir) {
  assert(setenv("BOOKS_STATE_DIR",dir.c_str(),1)==0);
  ReadingStatistics stats;
  const auto day=readingDay(1700000000);
  const std::string a(16,'a'),b(16,'b');
  assert(stats.secondsPerPage(a)==0);
  stats.addTime(day,a,"A",200);
  for(uint32_t i=0;i<4;++i)stats.finishPage(day,a,"A",0,0,i*10,i*10+10,false);
  assert(stats.secondsPerPage(a)==0);  // four pages say little
  stats.finishPage(day,a,"A",0,0,40,50,false);
  assert(stats.secondsPerPage(a)==40);
  assert(stats.secondsPerPage(b)==40);  // a new book: the reader's usual pace
  stats.addTime(day,b,"B",100000);
  for(uint32_t i=0;i<5;++i)stats.finishPage(day,b,"B",0,0,i*10,i*10+10,false);
  assert(stats.secondsPerPage(b)==600 && stats.secondsPerPage(a)==40);
}

static void json() {
  JsonValue v;
  assert(parseJson(R"({"a":[1,-2.5e1,true,null,"x\u00e9\ud83d\udc1f\ud83d\n"],"b":{}, "id":7})",v));
  assert(v.integer("id")==7 && v.get("a")->items.size()==5 && v.get("a")->items[1].number==-25);
  assert(v.get("a")->items[4].text=="x\xc3\xa9\xf0\x9f\x90\x9f\xef\xbf\xbd\n");
  assert(v.integer("a")==-1 && v.string("id").empty() && !v.get("none"));
  for(const char* bad:{"","{","[1,]","{\"a\"}","\"\\u12\"","\"\\ud83d\\u12\"","01x","[1] 2","nul","\"\n\"","{\"a\":1,}","-"})
    assert(!parseJson(bad,v));
  assert(!parseJson(std::string(100000,'['),v));
  assert(!parseJson("[1,2,3,4]",v,4) && parseJson("[1,2,3]",v,4));
  std::mt19937 random(7);
  const std::string seed=R"({"id":12,"files":[{"koreaderHash":"AB","n":-1.5e3}],"t":"\u00e9\ud83d\udc1f"})";
  for(int i=0;i<200000;++i) {
    std::string text=seed;
    for(int n=1+random()%4;n--;)text[random()%text.size()]=static_cast<char>(random());
    if(random()%3==0)text.resize(random()%text.size());
    (void)parseJson(text,v);
  }
}

static void chapterText() {
  const auto read=[](ChapterText& text,const std::string& xml) {
    XML_Parser parser=XML_ParserCreate(nullptr);
    text.attach(parser);
    const bool ok=XML_Parse(parser,xml.data(),static_cast<int>(xml.size()),1)==XML_STATUS_OK;
    XML_ParserFree(parser);
    return ok;
  };
  ChapterText text;
  assert(read(text,"<html><head><title>no</title></head><body>loose <P>a<B>b</B></P><p>c d</p><p>c  d</p></body></html>"));
  ChapterText::Passage p;
  assert(text.passage({0,5},p) && p.startPath=="//body" && p.text=="loose");
  assert(text.passage({6,8},p) && p.text=="ab" && p.startPath=="//body/p[1]" && p.startPath==p.endPath && p.utf16==2);
  assert(text.passage({7,11},p) && p.text=="b c d" && p.endPath=="//body/p[2]");
  assert(!text.passage({5,6},p) && !text.passage({900,901},p) && !text.passage({3,3},p));
  const auto second=text.find("c d","/body/p[3]");
  assert(second.begin==11 && second.end==15);
  assert(text.find("c d","//body/nothing[4]").begin==8 && !text.find("zz","//body").valid() && !text.find(" ","").valid());
  assert(ChapterText::canonical("//BODY/DIV/p[2]/text()[1].5")=="//body/div[1]/p[2]");
  assert(ChapterText::canonical("id(\"Aa\")")=="id(\"Aa\")" && ChapterText::canonical("").empty());
}

static void server() {
  const auto s=kavitaServer("https://h.example/base/api/koreader/ab-C_9/");
  assert(s.base=="https://h.example/base" && s.key=="ab-C_9");
  for(const char* bad:{"https://h/api/koreader/","https://sync.koreader.rocks","https://h/api/koreader/a/b",
                       "https://h/api/koreader/a?x=1","ftp://h/api/koreader/a","https://h/api/koreader/a%20b"})
    assert(!kavitaServer(bad).valid());
  assert(urlQueryEscape("Đ &")=="%C4%90%20%26");
}

static void ledger(const std::string& dir) {
  const std::string book=dir+"/b.epub";
  assert(loadKavitaLedger(book).empty());
  assert(appendKavitaLedger(book,{{5,{1,2,9}}}) && appendKavitaLedger(book,{{6,{2,0,4}}}));
  FILE* f=std::fopen(kavitaLedgerFile(book).c_str(),"ab");
  assert(f);std::fputs("7 1 9 2\nnoise\n8 1 1",f);std::fclose(f);  // reversed, junk, cut off
  const auto all=loadKavitaLedger(book);
  assert(all.size()==2 && all[1].id==6 && coversHighlight(all[0].range,{1,2,9}) && !coversHighlight(all[0].range,{1,1,9}));
  unlink(kavitaLedgerFile(book).c_str());
}

int main() {
  char dir[]="/tmp/books-units-XXXXXX";
  assert(mkdtemp(dir));
  flowLook(dir);pace(dir);json();chapterText();server();ledger(dir);
  (void)rmdir(dir);
}
