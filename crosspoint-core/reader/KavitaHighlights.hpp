// SPDX-License-Identifier: MIT
#pragma once
// Highlights shared with Kavita (0.8.8 or newer), through its Annotation API.
// The server and its key are those of the KOReader progress sync, whose Kavita
// address is <server>/api/koreader/<auth key>. The book is found by the same
// file hash, so only the very file Kavita has can match.
//
// Sync only ever adds, on both sides. A ledger beside the book's position
// lists what was exchanged, so a highlight removed on one side is neither
// restored there nor removed on the other.
#include "ChapterText.hpp"
#include "Highlights.hpp"
#include "JsonLite.hpp"
#include "KoreaderSync.hpp"
#include <cstdio>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

namespace books {
struct KavitaServer {
  std::string base,key;
  bool valid() const {return !base.empty() && !key.empty();}
};
inline KavitaServer kavitaServer(const std::string& syncUrl) {
  constexpr std::string_view path="/api/koreader/";
  const auto at=syncUrl.find(path);
  if(at==std::string::npos || !parseHttpUrl(syncUrl).valid)return {};
  std::string key=syncUrl.substr(at+path.size());
  while(!key.empty() && key.back()=='/')key.pop_back();
  // Exactly the key: nothing that could change the request it goes into.
  if(key.empty() || key.size()>256 ||
     key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_")!=std::string::npos)return {};
  return {syncUrl.substr(0,at),key};
}

struct KavitaBook {
  int chapter=0,volume=0,series=0,library=0;
  std::string user;
};
struct KavitaAnnotation {
  int id=0,page=0;
  std::string startPath,text;
};

inline std::string urlQueryEscape(const std::string& text) {
  std::string out;
  constexpr char hex[]="0123456789ABCDEF";
  for(unsigned char c:text) {
    if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')out+=static_cast<char>(c);
    else {out+='%';out+=hex[c>>4];out+=hex[c&15];}
  }
  return out;
}

class KavitaClient {
  KavitaServer server_;
  std::map<std::string,std::string> headers_;
  bool token_=false;
  static constexpr size_t maxAnswer=2u*1024*1024;

  static std::string problem(const HttpResponse& r) {
    if(r.status==401)return "Kavita refused the key";
    if(r.status==403)return "No access on Kavita";
    if(r.status==404)return "Needs Kavita 0.8.8 or newer";
    return r.error.empty()?"Kavita error "+std::to_string(r.status):r.error;
  }
  // Kavita before 0.8.9 takes a plugin's token instead of the key itself.
  bool signIn() {
    if(token_)return false;
    token_=true;
    std::string text;
    const auto r=httpRequest(server_.base+"/api/Plugin/authenticate?apiKey="+server_.key+"&pluginName=Books",
        [&](const char* p,size_t n){if(n>65536-text.size())return false;text.append(p,n);return true;},65536,"POST","",
        {{"Accept","application/json"},{"Content-Type","application/json"}});
    JsonValue user;
    if(!r.ok() || !parseJson(text,user))return false;
    const auto token=user.string("token");
    if(token.empty() || token.size()>4096 || unsafeHttpString(token))return false;
    headers_.erase("x-api-key");
    headers_["Authorization"]="Bearer "+token;
    return true;
  }
  bool call(const std::string& path,JsonValue& out,std::string& error,const std::string& body={}) {
    for(;;) {
      std::string text;
      auto headers=headers_;
      if(!body.empty())headers["Content-Type"]="application/json";
      const auto r=httpRequest(server_.base+path,[&](const char* p,size_t n) {
        if(n>maxAnswer-text.size())return false;
        text.append(p,n);return true;
      },maxAnswer,body.empty()?"GET":"POST",body,headers);
      if(r.status==401 && signIn())continue;
      if(!r.ok()) {error=problem(r);return false;}
      if(!parseJson(text,out)) {error="Kavita's answer was not understood";return false;}
      return true;
    }
  }
  static bool sameHash(const std::string& a,const std::string& b) {
    return !a.empty() && lowercaseHttp(a)==lowercaseHttp(b);
  }
  bool chapterIn(const JsonValue& volumes,const std::string& hash,KavitaBook& book) const {
    if(volumes.type!=JsonValue::Type::Array)return false;
    for(const auto& volume:volumes.items) {
      const auto* chapters=volume.get("chapters");
      if(!chapters)continue;
      for(const auto& chapter:chapters->items) {
        const auto* files=chapter.get("files");
        if(!files)continue;
        for(const auto& file:files->items) {
          if(!sameHash(file.string("koreaderHash"),hash))continue;
          book.chapter=chapter.integer("id",0);
          book.volume=volume.integer("id",0);
          return book.chapter>0;
        }
      }
    }
    return false;
  }

 public:
  explicit KavitaClient(KavitaServer server):server_(std::move(server)),
      headers_{{"Accept","application/json"},{"x-api-key",server_.key}} {}

  // Finds the book by its hash among the series that a search for one of
  // |names| (title, file name, series, author) brings up.
  bool findBook(const std::vector<std::string>& names,const std::string& hash,KavitaBook& book,std::string& error) {
    book={};error.clear();
    JsonValue who;
    if(!call("/api/koreader/"+server_.key+"/users/auth",who,error))return false;
    book.user=who.string("username");
    if(book.user.empty()) {error="Kavita refused the key";return false;}
    std::set<int> tried;
    for(const auto& name:names) {
      if(name.empty())continue;
      size_t cut=std::min<size_t>(name.size(),120);
      while(cut>0 && cut<name.size() && (static_cast<unsigned char>(name[cut])&0xc0)==0x80)--cut;
      JsonValue found;
      if(!call("/api/Search/search?includeChapterAndFiles=true&queryString="+urlQueryEscape(name.substr(0,cut)),found,error))
        return false;
      std::vector<std::pair<int,int>> candidates;  // series, library
      const auto add=[&](const char* group) {
        if(const auto* list=found.get(group))for(const auto& item:list->items)
          if(const int id=item.integer("seriesId",0);id>0)candidates.push_back({id,item.integer("libraryId",0)});
      };
      add("series");
      // A book inside a series is found by its own title among the chapters.
      std::vector<int> chapters;
      for(const char* group:{"files","chapters"})
        if(const auto* list=found.get(group))for(const auto& item:list->items)
          if(const int id=item.integer(group[0]=='f'?"chapterId":"id",0);id>0 && chapters.size()<8 &&
             std::find(chapters.begin(),chapters.end(),id)==chapters.end())chapters.push_back(id);
      for(const int id:chapters) {
        JsonValue series;
        std::string ignored;
        if(call("/api/Search/series-for-chapter?chapterId="+std::to_string(id),series,ignored))
          if(const int sid=series.integer("id",0);sid>0)candidates.push_back({sid,series.integer("libraryId",0)});
      }
      for(const auto& [series,library]:candidates) {
        if(httpAborted())return false;
        if(tried.size()>=24 || !tried.insert(series).second)continue;
        JsonValue volumes;
        // One series too large to read must not hide the others.
        std::string ignored;
        if(!call("/api/Series/volumes?seriesId="+std::to_string(series),volumes,ignored))continue;
        if(!chapterIn(volumes,hash,book))continue;
        book.series=series;book.library=library;
        return true;
      }
    }
    error="Kavita does not have this file";
    return false;
  }

  // This user's own highlights in the book.
  bool annotations(const KavitaBook& book,std::vector<KavitaAnnotation>& out,std::string& error) {
    out.clear();
    JsonValue all;
    if(!call("/api/Annotation/all?chapterId="+std::to_string(book.chapter),all,error))return false;
    if(all.type!=JsonValue::Type::Array) {error="Kavita's answer was not understood";return false;}
    for(const auto& item:all.items) {
      if(lowercaseHttp(item.string("ownerUsername"))!=lowercaseHttp(book.user))continue;
      KavitaAnnotation a{item.integer("id",0),item.integer("pageNumber"),item.string("xPath"),item.string("selectedText")};
      if(a.id>0 && a.page>=0 && !a.text.empty())out.push_back(std::move(a));
    }
    return true;
  }

  bool create(const KavitaBook& book,int page,const ChapterText::Passage& p,int& id,std::string& error) {
    const std::string body="{\"id\":0,\"xPath\":"+jsonQuoted(p.startPath)+",\"endingXPath\":"+jsonQuoted(p.endPath)+
        ",\"selectedText\":"+jsonQuoted(p.text)+
        ",\"comment\":\"\",\"commentHtml\":\"\",\"commentPlainText\":\"\",\"chapterTitle\":\"\",\"context\":"+
        jsonQuoted(p.text)+",\"highlightCount\":"+std::to_string(p.utf16)+
        ",\"containsSpoiler\":false,\"pageNumber\":"+std::to_string(page)+
        ",\"selectedSlotIndex\":0,\"likes\":[],\"seriesName\":\"\",\"libraryName\":\"\",\"chapterId\":"+
        std::to_string(book.chapter)+",\"volumeId\":"+std::to_string(book.volume)+",\"seriesId\":"+
        std::to_string(book.series)+",\"libraryId\":"+std::to_string(book.library)+
        ",\"ownerUserId\":0,\"ownerUsername\":\"\",\"ageRating\":0,"
        "\"createdUtc\":\"2000-01-01T00:00:00Z\",\"lastModifiedUtc\":\"2000-01-01T00:00:00Z\"}";
    JsonValue made;
    if(!call("/api/Annotation/create",made,error,body))return false;
    id=made.integer("id",0);
    if(id<=0) {error="Kavita's answer was not understood";return false;}
    return true;
  }
};

// What has been exchanged: Kavita's id and the range here. One line each,
// appended as each upload succeeds, so a cut-off sync never repeats one.
struct SyncedHighlight {int id=0;Highlight range;};
inline constexpr size_t kMaxSyncedHighlights=2048;
inline std::string kavitaLedgerFile(const std::string& book) {return positionFile(book)+".kavita";}
inline std::vector<SyncedHighlight> loadKavitaLedger(const std::string& book) {
  std::vector<SyncedHighlight> out;
  FILE* f=std::fopen(kavitaLedgerFile(book).c_str(),"rb");
  if(!f)return out;
  char line[96];
  while(out.size()<kMaxSyncedHighlights && std::fgets(line,sizeof line,f)) {
    int id=0;unsigned spine=0,begin=0,end=0;char last=0;
    if(std::sscanf(line,"%d %u %u %u%c",&id,&spine,&begin,&end,&last)!=5 || last!='\n' || id<=0)continue;
    const SyncedHighlight entry{id,{spine,begin,end}};
    if(validHighlight(entry.range))out.push_back(entry);
  }
  std::fclose(f);
  return out;
}
inline bool appendKavitaLedger(const std::string& book,const std::vector<SyncedHighlight>& entries) {
  if(entries.empty())return true;
  FILE* f=std::fopen(kavitaLedgerFile(book).c_str(),"ab");
  if(!f)return false;
  bool ok=true;
  for(const auto& e:entries)
    ok=std::fprintf(f,"%d %u %u %u\n",e.id,e.range.spine,e.range.begin,e.range.end)>0 && ok;
  ok=std::fflush(f)==0 && ok;
  ok=::fsync(fileno(f))==0 && ok;
  return std::fclose(f)==0 && ok;
}
inline bool coversHighlight(const Highlight& outer,const Highlight& inner) {
  return outer.spine==inner.spine && outer.begin<=inner.begin && inner.end<=outer.end;
}
} // namespace books
