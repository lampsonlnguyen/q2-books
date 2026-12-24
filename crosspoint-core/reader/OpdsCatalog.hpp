// SPDX-License-Identifier: MIT
#pragma once
// OPDS 1.x Atom SAX parser and safe same-origin EPUB downloads for Q2/Linux.
// Portable XML/ZIP reader infrastructure is reused; no ESP32 networking.
#include "ConnectedConfig.hpp"
#include "ConnectedHttp.hpp"
#include "OpdsAuth.hpp"
#include "ShelfDetails.hpp"
#include "ShelfLibrary.hpp"
#include <expat.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <ctime>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <dirent.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace books {
struct OpdsEntry {
  // Search and More are rows the shelf adds for a feed's search and
  // rel="next" links; they are not entries of the feed.
  enum class Kind {Catalog, Epub, Search, More};
  Kind kind=Kind::Catalog;
  std::string title;
  std::string author;
  std::string id;
  std::string href;
  std::string summary;    // plain text (an HTML <content> has its tags removed)
  std::string thumbnail;  // an OPDS image link (thumbnail preferred)
  std::string format="epub"; // of the file at href: epub, mobi or txt
};
// An HTML description as plain text: tags out, a paragraph or <br> a
// space, runs of spaces one, &nbsp; and the common entities decoded
// (expat already decoded the XML layer).
inline std::string opdsPlainText(const std::string& html,bool markup=true,size_t max=1500) {
  std::string out;
  bool space=false;
  for(size_t i=0;i<html.size() && out.size()<max;) {
    char c=html[i];
    if(c=='<' && markup) {
      const size_t close=html.find('>',i);
      if(close==std::string::npos)break;
      // A block (p, br, div, li, a heading...) ends a word; <b> or <i> does not.
      std::string name;
      for(size_t k=i+1;k<close && name.size()<10;++k) {
        const char t=html[k];
        if(t=='/' && name.empty())continue;
        if(!std::isalnum(static_cast<unsigned char>(t)))break;
        name+=static_cast<char>(std::tolower(static_cast<unsigned char>(t)));
      }
      static const char* const blocks[]={"p","br","div","li","ul","ol","tr","td","blockquote",
                                         "h1","h2","h3","h4","h5","h6","hr","dd","dt"};
      for(const char* block:blocks)if(name==block)space=true;
      i=close+1;continue;
    }
    if(c=='&' && markup) {
      static const struct {const char* name;const char* text;} entities[]={
        {"&amp;","&"},{"&lt;","<"},{"&gt;",">"},{"&quot;","\""},{"&#39;","'"},{"&apos;","'"},
        {"&nbsp;"," "},{"&mdash;","\xe2\x80\x94"},{"&ndash;","\xe2\x80\x93"},{"&hellip;","\xe2\x80\xa6"},
        {"&rsquo;","\xe2\x80\x99"},{"&lsquo;","\xe2\x80\x98"},{"&rdquo;","\xe2\x80\x9d"},{"&ldquo;","\xe2\x80\x9c"}};
      bool matched=false;
      for(const auto& e:entities)
        if(html.compare(i,std::strlen(e.name),e.name)==0) {
          if(e.text[0]==' ')space=true;
          else {if(space&&!out.empty())out+=' ';space=false;out+=e.text;}
          i+=std::strlen(e.name);matched=true;break;
        }
      if(matched)continue;
    }
    if(c==' '||c=='\n'||c=='\r'||c=='\t'){space=true;++i;continue;}
    if(space&&!out.empty())out+=' ';
    space=false;out+=c;++i;
  }
  // never end inside a UTF-8 sequence
  while(!out.empty() && (static_cast<unsigned char>(out.back())&0xC0)==0x80) {
    size_t lead=out.size()-1;
    while(lead>0 && (static_cast<unsigned char>(out[lead])&0xC0)==0x80)--lead;
    const unsigned char b=static_cast<unsigned char>(out[lead]);
    const size_t need=b>=0xF0?4:b>=0xE0?3:b>=0xC0?2:1;
    if(out.size()-lead>=need)break;
    out.erase(lead);
  }
  if(!out.empty() && (static_cast<unsigned char>(out.back())&0xC0)==0xC0)out.pop_back();
  return out;
}
struct OpdsFeed {
  std::string title;
  std::vector<OpdsEntry> entries;
  std::string error;
  std::string nextHref;        // rel="next": the following page of this feed
  std::string searchTemplate;  // an Atom URL template with {searchTerms}
  std::string searchDescription;  // an OpenSearch description to fetch
  bool offline=false;             // read from the card: the server was unreachable
  long long savedAt=0;            // when that copy was fetched (Unix time)
  int status=0;                   // the server's answer when it was refused
  std::string page{},pageUrl{};   // what came when it was no feed, and from where
};
inline std::string opdsLocalName(const XML_Char* raw) {
  if(!raw)return {};
  const std::string_view name(raw);
  const auto pos=name.find_last_of("|:");
  return std::string(name.substr(pos==std::string_view::npos?0:pos+1));
}
inline const char* opdsAttribute(const XML_Char** attrs,const char* name) {
  for(size_t i=0;attrs && attrs[i] && attrs[i+1];i+=2)
    if(opdsLocalName(attrs[i])==name)return attrs[i+1];
  return nullptr;
}
// A URL template ("{searchTerms}", OpenSearch's optional "{name?}") made
// absolute against the page: resolve with a placeholder that survives
// URL resolution, then put the braces back.
inline std::string resolveOpdsTemplate(const std::string& pageUrl,std::string href) {
  const std::string mark="BOOKSSEARCHTERMS";
  const size_t at=href.find("{searchTerms}");
  if(at==std::string::npos)return {};
  href.replace(at,13,mark);
  std::string resolved=resolveHttpHref(pageUrl,href);
  const size_t back=resolved.find(mark);
  if(back==std::string::npos)return {};
  resolved.replace(back,mark.size(),"{searchTerms}");
  return resolved;
}
inline std::string opdsPercentEncode(const std::string& text) {
  static const char* hex="0123456789ABCDEF";
  std::string out;
  for(unsigned char c:text) {
    if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')
      out.push_back(static_cast<char>(c));
    else {out.push_back('%');out.push_back(hex[c>>4]);out.push_back(hex[c&15]);}
  }
  return out;
}
// Fill a search template: {searchTerms} gets the encoded query; other
// OpenSearch parameters get their usual first-page values or nothing.
inline std::string fillOpdsSearchTemplate(const std::string& tpl,const std::string& query) {
  if(tpl.find("{searchTerms}")==std::string::npos || query.empty() || query.size()>200)return {};
  std::string out;
  for(size_t i=0;i<tpl.size();) {
    if(tpl[i]!='{'){out.push_back(tpl[i++]);continue;}
    const size_t close=tpl.find('}',i);
    if(close==std::string::npos || close-i>40)return {};
    std::string name=tpl.substr(i+1,close-i-1);
    if(!name.empty()&&name.back()=='?')name.pop_back();
    if(const size_t colon=name.find(':');colon!=std::string::npos)name.erase(0,colon+1);
    if(name=="searchTerms")out+=opdsPercentEncode(query);
    else if(name=="startPage"||name=="startIndex")out+= name=="startPage"?"1":"0";
    else if(name=="count")out+="20";
    else if(name=="language"||name=="inputEncoding"||name=="outputEncoding")
      out+= name=="language"?"*":"UTF-8";
    i=close+1;
  }
  return parseHttpUrl(out).valid?out:std::string();
}
// The Atom template from an OpenSearch description document.
inline std::string parseOpenSearchTemplate(const std::string& pageUrl,const std::string& xml) {
  if(xml.size()>64u*1024u)return {};
  struct State {std::string found;std::string page;int depth=0;bool bad=false;} state;
  state.page=pageUrl;
  XML_Parser parser=XML_ParserCreateNS(nullptr,'|');
  if(!parser)return {};
  XML_SetUserData(parser,&state);
  XML_SetElementHandler(parser,
    [](void* opaque,const XML_Char* name,const XML_Char** attrs) {
      auto& st=*static_cast<State*>(opaque);
      if(++st.depth>16){st.bad=true;return;}
      if(opdsLocalName(name)!="Url" || !st.found.empty())return;
      const char* type=opdsAttribute(attrs,"type");
      const char* tpl=opdsAttribute(attrs,"template");
      if(!type||!tpl||std::strlen(tpl)>1500)return;
      if(std::string(type).find("atom+xml")==std::string::npos)return;
      st.found=resolveOpdsTemplate(st.page,tpl);
    },
    [](void* opaque,const XML_Char*) {auto& st=*static_cast<State*>(opaque);if(st.depth)--st.depth;});
  const bool ok=XML_Parse(parser,xml.data(),static_cast<int>(xml.size()),XML_TRUE)==XML_STATUS_OK;
  XML_ParserFree(parser);
  return ok&&!state.bad?state.found:std::string();
}
// The URL to search a feed for |query|, fetching its OpenSearch description
// when the feed links one. Empty, with |error| set, when there is none.
inline std::string opdsSearchUrl(const OpdsFeed& feed,const std::string& query,std::string& error,
                                 const OpdsServer& server={}) {
  std::string tpl=feed.searchTemplate;
  if(tpl.empty() && !feed.searchDescription.empty()) {
    std::string xml;
    const auto response=opdsGetText(server,feed.searchDescription,xml,64u*1024u);
    if(!response.ok()){error=response.error.empty()?"Search description failed":response.error;return {};}
    tpl=parseOpenSearchTemplate(feed.searchDescription,xml);
  }
  if(tpl.empty()){error="This catalog has no search";return {};}
  const std::string url=fillOpdsSearchTemplate(tpl,query);
  if(url.empty())error="Bad search template";
  return url;
}
struct OpdsParserState {
  OpdsFeed* feed=nullptr;
  OpdsEntry current{};
  std::string text;
  std::string field;
  std::string pageUrl;
  bool inEntry=false;
  bool inAuthor=false;
  bool entryLink=false;
  int formatRank=0;          // of entryLink's file: EPUB 3, MOBI 2, TXT 1
  bool thumbnailLink=false;  // the entry's image is a thumbnail, not the full cover
  bool contentHtml=false;
  bool valid=true;
  size_t depth=0;
  size_t bookCount=0;
};
inline void XMLCALL opdsStart(void* opaque,const XML_Char* name,
                             const XML_Char** attrs) {
  auto& state=*static_cast<OpdsParserState*>(opaque);
  if(++state.depth>40){state.valid=false;return;}
  const std::string tag=opdsLocalName(name);
  if(state.depth==1 && tag!="feed"){state.valid=false;return;}  // a well-formed web page
  if(tag=="entry") {
    state.inEntry=true;state.inAuthor=false;state.entryLink=false;
    state.thumbnailLink=false;state.formatRank=0;
    state.current={};
  } else if(tag=="author" && state.inEntry)state.inAuthor=true;
  else if(tag=="link" && !state.inEntry && state.depth==2) {
    // Feed-level links (children of <feed>): paging and search.
    const char* href=opdsAttribute(attrs,"href");
    const char* type=opdsAttribute(attrs,"type");
    const char* rel=opdsAttribute(attrs,"rel");
    const std::string relationship=rel?rel:"",mime=type?type:"";
    if(href && std::strlen(href)<1500) {
      if(relationship=="next") {
        state.feed->nextHref=resolveHttpHref(state.pageUrl,href);
      } else if(relationship=="search") {
        const std::string raw=href;
        if(mime.find("opensearchdescription")!=std::string::npos)
          state.feed->searchDescription=resolveHttpHref(state.pageUrl,raw);
        else if(raw.find("{searchTerms}")!=std::string::npos &&
                (mime.empty()||mime.find("atom+xml")!=std::string::npos))
          state.feed->searchTemplate=resolveOpdsTemplate(state.pageUrl,raw);
      }
    }
  } else if(tag=="link" && state.inEntry) {
    const char* href=opdsAttribute(attrs,"href");
    const char* type=opdsAttribute(attrs,"type");
    const char* rel=opdsAttribute(attrs,"rel");
    if(href && std::strlen(href)<1500) {
      const std::string resolved=resolveHttpHref(state.pageUrl,href);
      if(!resolved.empty()) {
        const std::string mime=type?type:"";
        const std::string relationship=rel?rel:"";
        // An entry's EPUB, else a MOBI or text file (Koona Books offers a
        // book in every format it has). Those two only as an acquisition:
        // a text/plain link can be anything.
        const bool acquire=relationship.rfind("http://opds-spec.org/acquisition",0)==0 &&
          relationship.find("/buy")==std::string::npos && relationship.find("/borrow")==std::string::npos &&
          relationship.find("/subscribe")==std::string::npos && relationship.find("/sample")==std::string::npos;
        const int rank=mime.find("application/epub+zip")!=std::string::npos?3:
          acquire && mime.find("application/x-mobipocket-ebook")!=std::string::npos?2:
          acquire && mime.rfind("text/plain",0)==0?1:0;
        const bool thumb=relationship=="http://opds-spec.org/image/thumbnail" ||
                         relationship=="http://opds-spec.org/thumbnail" ||
                         relationship=="x-stanza-cover-image-thumbnail";
        const bool image=thumb || relationship=="http://opds-spec.org/image" ||
                         relationship=="http://opds-spec.org/cover" ||
                         relationship=="x-stanza-cover-image";
        if(image && (thumb || !state.thumbnailLink)) {
          state.current.thumbnail=resolved;
          state.thumbnailLink=thumb;
        }
        const bool navigation=mime.find("application/atom+xml")!=std::string::npos ||
          relationship.find("subsection")!=std::string::npos ||
          relationship.find("navigation")!=std::string::npos;
        if(rank && rank>=state.formatRank) {
          state.formatRank=rank;
          state.current.format=rank==3?"epub":rank==2?"mobi":"txt";
          state.current.kind=OpdsEntry::Kind::Epub;
          state.current.href=resolved;
          state.entryLink=true;
        } else if(!state.entryLink && navigation) {
          state.current.kind=OpdsEntry::Kind::Catalog;
          state.current.href=resolved;
        }
      }
    }
  }
  if(tag=="title"||tag=="name"||tag=="id"||
     (state.inEntry && (tag=="summary"||tag=="content"))) {
    state.field=tag;state.text.clear();
    if(tag=="content"||tag=="summary") {
      const char* type=opdsAttribute(attrs,"type");
      state.contentHtml=type && (std::strcmp(type,"html")==0 || std::strcmp(type,"xhtml")==0 ||
                                 std::strstr(type,"html")!=nullptr);
    }
  }
}
inline void XMLCALL opdsCharacter(void* opaque,const XML_Char* data,int size) {
  auto& state=*static_cast<OpdsParserState*>(opaque);
  if(!state.field.empty() && size>0 && state.text.size()<3000) {
    const size_t take=std::min<size_t>(
        static_cast<size_t>(size),3000-state.text.size());
    state.text.append(data,take);
  }
}
inline void XMLCALL opdsEnd(void* opaque,const XML_Char* name) {
  auto& state=*static_cast<OpdsParserState*>(opaque);
  const std::string tag=opdsLocalName(name);
  if(tag==state.field) {
    if(state.inEntry) {
      if(tag=="title" && !state.inAuthor)state.current.title=state.text;
      else if(tag=="name"&&state.inAuthor)state.current.author=state.text;
      else if(tag=="id")state.current.id=state.text;
      else if(tag=="summary" || (tag=="content" && state.current.summary.empty()))
        state.current.summary=opdsPlainText(state.text,state.contentHtml);
    } else if(tag=="title"&&state.feed->title.empty())
      state.feed->title=state.text;
    state.field.clear();state.text.clear();
  }
  if(tag=="author")state.inAuthor=false;
  if(tag=="entry") {
    if(!state.current.href.empty() && state.feed->entries.size()<96) {
      if(state.current.title.empty())state.current.title="Untitled";
      state.feed->entries.push_back(std::move(state.current));
    }
    state.inEntry=false;state.entryLink=false;
  }
  if(state.depth) --state.depth;
}
inline OpdsFeed parseOpdsFeed(const std::string& pageUrl,
                              const std::string& xml) {
  OpdsFeed feed;
  if(!parseHttpUrl(pageUrl).valid || xml.empty() ||
     xml.size()>512u*1024u) {
    feed.error="Invalid catalog URL or XML size";return feed;
  }
  OpdsParserState state;
  state.feed=&feed;state.pageUrl=pageUrl;
  XML_Parser parser=XML_ParserCreateNS(nullptr,'|');
  if(!parser){feed.error="XML parser unavailable";return feed;}
  XML_SetUserData(parser,&state);
  XML_SetElementHandler(parser,opdsStart,opdsEnd);
  XML_SetCharacterDataHandler(parser,opdsCharacter);
  const bool valid=XML_Parse(parser,xml.data(),
      static_cast<int>(xml.size()),XML_TRUE)==XML_STATUS_OK && state.valid;
  XML_ParserFree(parser);
  if(!valid){feed.entries.clear();feed.error="Invalid OPDS XML";}
  return feed;
}
// M4 offline catalog: every page read is kept on the card (the state
// folder, mode 0600: Kavita puts its API key in catalog URLs), at most
// kOpdsCacheFiles pages and kOpdsCacheBytes in all, the oldest dropped
// first. When the server can't be reached the page's last copy is shown.
inline constexpr size_t kOpdsCacheFiles=64;
inline constexpr long long kOpdsCacheBytes=8ll*1024*1024;
inline std::string opdsCacheDir() {
  const std::string conf=connectedConfigPath();
  return conf.substr(0,conf.find_last_of('/'))+"/opds-cache";
}
inline uint64_t opdsFnv64(const std::string& text);
inline std::string opdsCacheFile(const std::string& url) {
  char name[32]{};
  std::snprintf(name,sizeof(name),"/%016llx.xml",
                static_cast<unsigned long long>(opdsFnv64(url)));
  return opdsCacheDir()+name;
}
inline void trimOpdsCache() {
  const std::string dir=opdsCacheDir();
  DIR* folder=::opendir(dir.c_str());
  if(!folder)return;
  struct Item {std::string path;long long size;long long mtime;};
  std::vector<Item> items;
  while(const dirent* entry=::readdir(folder)) {
    const std::string name=entry->d_name;
    if(name.size()!=20 || name.compare(16,4,".xml")!=0)continue;
    struct stat info{};
    const std::string path=dir+"/"+name;
    if(::lstat(path.c_str(),&info)==0 && S_ISREG(info.st_mode))
      items.push_back({path,static_cast<long long>(info.st_size),static_cast<long long>(info.st_mtime)});
  }
  ::closedir(folder);
  std::sort(items.begin(),items.end(),[](const Item& a,const Item& b){return a.mtime>b.mtime;});
  long long total=0;
  for(size_t i=0;i<items.size();++i) {
    total+=items[i].size;
    if(i>=kOpdsCacheFiles || total>kOpdsCacheBytes)::unlink(items[i].path.c_str());
  }
}
inline void saveOpdsCache(const std::string& url,const std::string& xml) {
  if(xml.empty() || xml.size()>512u*1024u)return;
  const std::string dir=opdsCacheDir();
  if(::mkdir(dir.c_str(),0700)!=0 && errno!=EEXIST)return;
  const std::string file=opdsCacheFile(url),temp=file+".tmp";
  const int fd=::open(temp.c_str(),O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0)return;
  const std::string head="BOOKS-OPDS1 "+url+"\n";
  bool ok=true;
  for(const std::string* part:{&head,&xml})
    for(size_t off=0;ok && off<part->size();) {
      const ssize_t n=::write(fd,part->data()+off,part->size()-off);
      if(n<=0)ok=false;else off+=static_cast<size_t>(n);
    }
  if(::close(fd)!=0)ok=false;
  if(!ok || ::rename(temp.c_str(),file.c_str())!=0){::unlink(temp.c_str());return;}
  trimOpdsCache();
}
// The kept copy of |url|, if any (with the time it was saved).
inline bool loadOpdsCache(const std::string& url,std::string& xml,long long& savedAt) {
  xml.clear();
  const std::string file=opdsCacheFile(url);
  struct stat info{};
  if(::lstat(file.c_str(),&info)!=0 || !S_ISREG(info.st_mode) ||
     info.st_size>static_cast<off_t>(600u*1024u))return false;
  FILE* in=std::fopen(file.c_str(),"rb");
  if(!in)return false;
  std::string text(static_cast<size_t>(info.st_size),'\0');
  const size_t got=std::fread(text.data(),1,text.size(),in);
  std::fclose(in);
  text.resize(got);
  const std::string head="BOOKS-OPDS1 "+url+"\n";
  if(text.compare(0,head.size(),head)!=0)return false;  // another URL with the same hash
  xml=text.substr(head.size());
  savedAt=static_cast<long long>(info.st_mtime);
  return !xml.empty();
}
// Worth one more try: no answer at all (refused, reset, timed out, DNS) or
// a server error. Not a 4xx: the same request gets the same answer.
inline bool opdsRetryable(const HttpResponse& response) {
  return !response.ok() && !httpAborted() &&
         (response.status==0 || response.status>=500);
}
inline unsigned& opdsRetryDelayMs() {static unsigned delay=1500;return delay;}
inline void opdsRetryPause() {
  for(unsigned waited=0;waited<opdsRetryDelayMs() && !httpAborted();waited+=50)::usleep(50000);
}
inline OpdsFeed fetchOpdsFeed(const std::string& url,const OpdsServer& server={}) {
  OpdsFeed feed;
  std::string xml;
  auto response=opdsGetText(server,url,xml,512u*1024u);
  if(opdsRetryable(response)) {
    opdsRetryPause();
    if(!httpAborted())response=opdsGetText(server,url,xml,512u*1024u);
  }
  if(!response.ok()) {
    feed.error=response.error.empty()?"Catalog request failed":response.error;
    feed.status=response.status;
    // Unreachable (not refused: a 401 or 404 is the server's answer): the kept copy.
    long long savedAt=0;
    std::string kept;
    if(opdsRetryable(response) && loadOpdsCache(url,kept,savedAt)) {
      auto cached=parseOpdsFeed(url,kept);
      if(cached.error.empty()) {
        cached.offline=true;cached.savedAt=savedAt;
        return cached;
      }
    }
    return feed;
  }
  feed=parseOpdsFeed(url,xml);
  if(feed.error.empty())saveOpdsCache(url,xml);
  else {feed.page=std::move(xml);feed.pageUrl=response.url;}
  return feed;
}
// Feed links in a web page: <link type="application/atom+xml" href=...> in its
// head, or a link that says it is an OPDS feed. Same server only.
inline std::vector<std::string> opdsLinksInPage(const std::string& pageUrl,const std::string& html) {
  std::vector<std::string> found;
  const std::string low=lowercaseHttp(html);
  const auto attribute=[&](size_t from,size_t to,const std::string& name) {
    for(size_t at=low.find(name+"=",from);at!=std::string::npos && at<to;at=low.find(name+"=",at+1)) {
      if(!std::isspace(static_cast<unsigned char>(low[at-1])))continue;
      size_t i=at+name.size()+1;
      const char quote=i<to && (html[i]=='"' || html[i]=='\'')?html[i++]:'\0';
      const size_t end=quote?html.find(quote,i):html.find_first_of(" \t\r\n>",i);
      return end==std::string::npos || end>to?std::string():opdsPlainText(html.substr(i,end-i));
    }
    return std::string();
  };
  for(size_t at=0;found.size()<3 && (at=low.find('<',at))!=std::string::npos;++at) {
    const bool link=low.compare(at,6,"<link ")==0;
    if(!link && low.compare(at,3,"<a ")!=0)continue;
    const size_t end=low.find('>',at);
    if(end==std::string::npos)break;
    const std::string type=lowercaseHttp(attribute(at,end,"type")),href=attribute(at,end,"href");
    if(href.empty() || (type.find("application/atom+xml")==std::string::npos &&
                        (link || lowercaseHttp(href).find("opds")==std::string::npos)))continue;
    const std::string url=resolveHttpHref(pageUrl,href);
    if(!url.empty() && std::find(found.begin(),found.end(),url)==found.end())found.push_back(url);
  }
  return found;
}
// A server's address as people have it, which may be its web page and not its
// feed (Koona Books shows one address for a browser and a reader): the feed
// itself, else the feeds the page links to, else the usual places on it.
// |url| becomes the feed's address.
inline OpdsFeed findOpdsFeed(std::string& url,const OpdsServer& server) {
  auto feed=fetchOpdsFeed(url,server);
  if(feed.error.empty() || httpAborted())return feed;
  if(feed.page.empty() && feed.status!=404 && feed.status!=406)return feed;  // no answer, or not signed in
  auto places=feed.page.empty()?std::vector<std::string>{}:opdsLinksInPage(feed.pageUrl,feed.page);
  if(parseHttpUrl(url).target=="/")
    for(const char* usual:{"/opds","/opds/v1.2/catalog","/opds/1.2"}) {
      const std::string place=resolveHttpHref(url,usual);
      if(std::find(places.begin(),places.end(),place)==places.end())places.push_back(place);
    }
  for(const auto& place:places) {
    if(httpAborted())break;
    auto found=fetchOpdsFeed(place,server);
    if(found.error.empty()) {url=place;return found;}
  }
  return feed;
}
inline uint64_t opdsFnv64(const std::string& text) {
  uint64_t hash=14695981039346656037ull;
  for(unsigned char byte:text){hash^=byte;hash*=1099511628211ull;}
  return hash;
}
inline std::string opdsDestination(const std::string& booksRoot,
                                   const OpdsEntry& entry) {
  if(entry.kind!=OpdsEntry::Kind::Epub ||
     booksRoot.empty() || booksRoot.size()>750 ||
     !parseHttpUrl(entry.href).valid)return {};
  std::string label;
  for(unsigned char c:entry.title) {
    if(label.size()>=32)break;
    if(std::isalnum(c) && c<128)label+=static_cast<char>(c);
    else if((c==' '||c=='-'||c=='_') && !label.empty()&&label.back()!='-')
      label+='-';
  }
  if(label.empty())label="Book";
  char id[24]{};
  std::snprintf(id,sizeof(id),"-%016llx.",
                static_cast<unsigned long long>(opdsFnv64(entry.href)));
  return booksRoot+"/Online/"+label+id+(entry.format=="mobi"?"mobi":entry.format=="txt"?"txt":"epub");
}
// Removes .part files in Books/Online that no running download holds (a
// reader killed mid-transfer leaves one). Returns how many were removed.
inline int sweepStaleOpdsDownloads(const std::string& booksRoot) {
  const std::string folder=booksRoot+"/Online";
  DIR* dir=::opendir(folder.c_str());
  if(!dir)return 0;
  int removed=0;
  while(const dirent* entry=::readdir(dir)) {
    const std::string name=entry->d_name;
    if(name.size()<=5 || name.compare(name.size()-5,5,".part")!=0)continue;
    const std::string path=folder+"/"+name;
    const int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)continue;
    struct stat info{};
    if(::fstat(fd,&info)==0 && S_ISREG(info.st_mode) && ::flock(fd,LOCK_EX|LOCK_NB)==0 &&
       ::unlink(path.c_str())==0)++removed;
    ::close(fd);
  }
  ::closedir(dir);
  return removed;
}
inline bool opdsDownloadEpub(const std::string& booksRoot,
                             const OpdsEntry& entry,
                             std::string& saved,std::string& error,
                             const OpdsServer& server={}) {
  saved.clear();error.clear();
  const std::string file=opdsDestination(booksRoot,entry);
  if(file.empty()) {error="Invalid download link";return false;}
  const auto root=parseHttpUrl(entry.href);
  if(!root.valid) {error="HTTPS requires a supported TLS transport";return false;}
  const std::string folder=booksRoot+"/Online";
  struct stat info{};
  if(::lstat(booksRoot.c_str(),&info)!=0 || !S_ISDIR(info.st_mode) ||
     (::lstat(folder.c_str(),&info)==0 && !S_ISDIR(info.st_mode))) {
    error="Books directory unavailable";return false;
  }
  if(::mkdir(folder.c_str(),0755)!=0 && errno!=EEXIST) {
    error="Cannot create Online folder";return false;
  }
  if(::lstat(file.c_str(),&info)==0) {
    if(S_ISREG(info.st_mode)) {saved=file;return true;}
    error="File destination not regular";return false;
  }
  const std::string temp=file+".part";
  // The .part is locked for as long as its download runs. One left by a reader
  // that was killed mid-transfer (Q2 Pod SIGKILLs 3 s after Return's SIGTERM)
  // holds no lock: take it over, instead of refusing every later attempt.
  int fd=::open(temp.c_str(),O_WRONLY|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0) {error="Download destination unwritable";return false;}
  struct stat partInfo{};
  if(::fstat(fd,&partInfo)!=0 || !S_ISREG(partInfo.st_mode)) {
    ::close(fd);error="File destination not regular";return false;
  }
  if(::flock(fd,LOCK_EX|LOCK_NB)!=0) {
    ::close(fd);error="Download already in progress";return false;
  }
  if(::ftruncate(fd,0)!=0) {::close(fd);::unlink(temp.c_str());error="Cannot save EPUB";return false;}
  size_t bytes=0;
  bool writeOk=true;
  char first[4]{};size_t firstCount=0;
  HttpResponse response;
  for(int attempt=0;attempt<2;++attempt) {
  if(attempt) {  // nothing arrived the first time: once more, after a pause
    if(bytes || !opdsRetryable(response))break;
    opdsRetryPause();
    if(httpAborted())break;
  }
  response=opdsRequest(server,entry.href,[&](const char* block,size_t len) {
    const size_t check=std::min(len,sizeof(first)-firstCount);
    if(check){std::memcpy(first+firstCount,block,check);firstCount+=check;}
    for(size_t off=0;off<len;) {
      const ssize_t n=::write(fd,block+off,len-off);
      if(n<=0){writeOk=false;return false;}
      off+=static_cast<size_t>(n);
    }
    bytes+=len;return true;
  },32u*1024u*1024u);
  if(response.ok())break;
  }
  if(::fsync(fd)!=0)writeOk=false;
  // Keep the .part locked until it is renamed or removed, so no other
  // download can take it over in between.
  struct PartGuard {int fd;~PartGuard(){::close(fd);}} part{fd};
  const bool epub=entry.format!="mobi" && entry.format!="txt";
  const bool genuine=epub?bytes>=32 && firstCount==4 && std::memcmp(first,"PK\003\004",4)==0:
      entry.format=="mobi"?isPalmEbookFile(temp):
      // text, not a sign-in page sent in its place
      bytes>0 && !std::memchr(first,'\0',firstCount) && first[0]!='<';
  if(!response.ok() || !writeOk || !genuine) {
    ::unlink(temp.c_str());
    error=!response.error.empty()?response.error:epub?"Not a complete EPUB ZIP":"Not a complete book";
    return false;
  }
  // Never follow an existing file or overwrite a different edition.
  if(::lstat(file.c_str(),&info)==0) {
    ::unlink(temp.c_str());error="Destination already exists";return false;
  }
  if(::rename(temp.c_str(),file.c_str())!=0) {
    ::unlink(temp.c_str());error="Cannot save EPUB";return false;
  }
  (void)saveShelfDetails(file,{entry.title,entry.author});
  saved=file;
  return true;
}
} // namespace books
