// SPDX-License-Identifier: MIT
// First real EPUB-to-Q2 vertical slice: original CrossPoint ZIP/OPF, ParsedText,
// TextBlock, GfxRenderer and font rasterizer, with POSIX XML and Q2 display/input.
// XHTML structure extraction is provisional. CSS, images, ruby and links are
// NOT faithfully rendered until original ChapterHtmlSlimParser is ported.
#include "AppDir.hpp"
#include <BidiUtils.h>
#include <BookMetadataCache.h>
#include <ContainerParser.h>
#include <ContentOpfParser.h>
#include <CssParser.h>
#include <HalStorage.h>
#include <Epub.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <ParsedText.h>
#include <Page.h>
#include <Section.h>
#include <ReaderRenderSpec.h>
#include <Epub/XmlRepairPipeline.h>
#include <Epub/blocks/ImageBlock.h>
#include <Q2Controls.hpp>
#include <SdCardFont.h>
#include "Typography.hpp"
#include "FontPacks.hpp"
#include "ScriptFonts.hpp"
#include "ReadingPosition.hpp"
#include "ReadingStatistics.hpp"
#include "ReaderPreferences.hpp"
#include "TxtPackage.hpp"
#include "HtmlPackage.hpp"
#include "MarkdownPackage.hpp"
#include "MobiPackage.hpp"
#include "T9Keypad.hpp"
#include "LegacyStateMigration.hpp"
#include "About.hpp"
#include "Clippings.hpp"
#include "UiLanguage.hpp"
#include "Q2Theme.hpp"
#include "Q2Display.hpp"
#include "StatusBar.hpp"
#include "MenuLayout.hpp"
#include "UiText.hpp"
#include "MenuLanguageFont.hpp"
#include "SmoothGlyphs.hpp"
#include "ReadingLayout.hpp"
#include "Utf8Label.hpp"
#include "ShelfHistory.hpp"
#include "ShelfSort.hpp"
#include "ShelfFolders.hpp"
#include "ShelfDetails.hpp"
#include "ShelfCover.hpp"
#include "ShelfGrid.hpp"
#include "ShelfArtwork.hpp"
#include "ShelfProgress.hpp"
#include "ShelfIndexer.hpp"
#include "ShelfCollections.hpp"
#include "ShelfReadingStatus.hpp"
#include "BookSearch.hpp"
#include "EmbeddedBookFont.hpp"
#include "ReaderLinks.hpp"
#include "Highlights.hpp"
#include "SelectionGeometry.hpp"
#include "OfflineDictionary.hpp"
#include "FootnotePreview.hpp"
#include "OpdsCatalog.hpp"
#include "OpdsCover.hpp"
#include "BookReceiver.hpp"
#include "ReadingList.hpp"
#include "KavitaHighlights.hpp"
#include "KoreaderSync.hpp"
#include "UserGuide.hpp"
#include <ProgressMapper.h>
#include <ProgressComparison.h>
#include "ShelfLibrary.hpp"
#include "ShelfSearch.hpp"
#include "Bookmarks.hpp"
#include "PngPreview.hpp"
#include "JpegPreview.hpp"
#include <Q2SocketInput.hpp>
#include <ZipFile.h>
#include <builtinFonts/notosans_12_regular.h>
#include <expat.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <csignal>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifndef BOOKS_Q2_RUNTIME
#include <filesystem>
#endif
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <sys/stat.h>
#include <sys/resource.h>
#include <dirent.h>
#include <cctype>
#include <unistd.h>

namespace {
constexpr size_t MAX_XML_BYTES = 4 * 1024 * 1024;
constexpr size_t MAX_SEARCH_XML_BYTES = 16 * 1024 * 1024;
constexpr size_t MAX_TEXT_BYTES = 2 * 1024 * 1024;
constexpr size_t MAX_BLOCKS = 16000;
constexpr size_t MAX_PAGES_PER_SPINE = 512;
// The page's text area. The Q2's glass rounds its corners (80 px radius, as
// Q2 Pod calibrates it): between y 40 and 282 a 14 px margin clears them; the
// bands above and below hold the status and the progress (drawProgress).
constexpr int SCREEN_H = 320, LEFT = 14, TOP = 40;
constexpr int TEXT_WIDTH = 345, BOTTOM = 282;
volatile std::sig_atomic_t interrupted = 0;
books::MenuLanguageFont menuLanguageFont;
std::string clippedLabel(const std::string&,size_t);
void exitOnSignal(int) { interrupted = 1; }

bool installExitHandlers() {
  struct sigaction action{};
  action.sa_handler=exitOnSignal;
  sigemptyset(&action.sa_mask);
  if(sigaction(SIGINT,&action,nullptr)==0 && sigaction(SIGTERM,&action,nullptr)==0)
    return true;
  std::perror("Books: cannot install exit handlers");
  return false;
}

using ReaderClock = std::chrono::steady_clock;
constexpr auto positionSaveInterval = std::chrono::seconds(5);
// Reading settings rows (showTypographyMenu): 16 settings/actions, then Focus
// reading (16), Auto turn (17) and Go to percent (18).
constexpr int kPageWarmthItem = 24;
constexpr int kSmoothTextItem = 25, kTimeLeftItem = 26, kHighlightSyncItem = 27;
constexpr int kTypographyItems = 28;

// A finite ceiling also covers a shutdown signal arriving just before poll.
int waitForReaderInput(const books::Q2SocketInput& input,ReaderClock::time_point deadline) {
  if(interrupted)return 0;
  const auto now=ReaderClock::now();
  const auto delay=std::min(now+std::chrono::seconds(1),deadline)-now;
  const auto timeout=std::max(std::chrono::milliseconds(0),
      std::chrono::ceil<std::chrono::milliseconds>(delay));
  return input.waitForInput(static_cast<int>(timeout.count()));
}

int loadWheelSensitivity() {
  std::unique_ptr<std::FILE,decltype(&std::fclose)> config(
      std::fopen("/mnt/data/config.ini","r"),&std::fclose);
  if(!config)return books::defaultWheelSensitivity;
  const auto trim=[](std::string_view text) {
    const auto first=text.find_first_not_of(" \t\r\n");
    if(first==std::string_view::npos)return std::string_view{};
    return text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
  };
  bool inQ2Pod=false;
  char buffer[256];
  while(std::fgets(buffer,sizeof(buffer),config.get())) {
    const auto line=trim(buffer);
    if(line.starts_with('['))inQ2Pod=line=="[Q2POD]";
    const auto equals=line.find('=');
    if(inQ2Pod && equals!=std::string_view::npos &&
       trim(line.substr(0,equals))=="WHEELSENSITIVITY")
      return books::parseWheelSensitivity(trim(line.substr(equals+1)));
  }
  return books::defaultWheelSensitivity;
}

// Page draws of a profiled session (SessionProfile): those rendered anew, and
// those from the raster cache.
struct PageDrawProfile {
  bool enabled=false;
  std::vector<uint32_t> drawn,cached;  // microseconds
  static void print(const char* name,std::vector<uint32_t>& us) {
    if(us.empty())return;
    std::sort(us.begin(),us.end());
    const auto at=[&](size_t percent) {return us[(us.size()-1)*percent/100];};
    std::fprintf(stderr,"Books pages %s: count=%zu p50_us=%u p95_us=%u max_us=%u\n",
                 name,us.size(),at(50),at(95),us.back());
  }
} pageDraws;
class SessionProfile {
  ReaderClock::time_point start_=ReaderClock::now();
  struct rusage initial_{};
  bool enabled_=false;
  static long long micros(const timeval& time) {
    return static_cast<long long>(time.tv_sec)*1000000+time.tv_usec;
  }
 public:
  SessionProfile() {
    const char* value=std::getenv("BOOKS_PROFILE_SESSION");
    enabled_=value && std::strcmp(value,"1")==0 && getrusage(RUSAGE_SELF,&initial_)==0;
    pageDraws.enabled=enabled_;
  }
  ~SessionProfile() {
    struct rusage usage{};
    if(!enabled_ || getrusage(RUSAGE_SELF,&usage)!=0)return;
    PageDrawProfile::print("drawn",pageDraws.drawn);
    PageDrawProfile::print("cached",pageDraws.cached);
    const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(
        ReaderClock::now()-start_).count();
    std::fprintf(stderr,
        "Books session: elapsed_ms=%lld user_cpu_us=%lld system_cpu_us=%lld "
        "maxrss_kb=%ld read_blocks=%ld written_blocks=%ld voluntary_switches=%ld "
        "involuntary_switches=%ld\n",
        static_cast<long long>(elapsed),
        micros(usage.ru_utime)-micros(initial_.ru_utime),
        micros(usage.ru_stime)-micros(initial_.ru_stime),
        usage.ru_maxrss,usage.ru_inblock-initial_.ru_inblock,
        usage.ru_oublock-initial_.ru_oublock,
        usage.ru_nvcsw-initial_.ru_nvcsw,usage.ru_nivcsw-initial_.ru_nivcsw);
  }
};

std::string_view localName(std::string_view tag) {
  const size_t separator = tag.find_last_of("|:");
  if (separator != std::string_view::npos) tag.remove_prefix(separator + 1);
  return tag;
}
bool isParagraph(std::string_view n) {
  return n == "p" || n == "h1" || n == "h2" || n == "h3" ||
         n == "h4" || n == "h5" || n == "h6" || n == "li" ||
         n == "blockquote" || n == "pre" || n == "dt" || n == "dd" ||
         n == "div" || n == "section" || n == "article" ||
         n == "figcaption" || n == "caption" || n == "td" || n == "th";
}
bool skipTag(std::string_view n) {
  return n == "script" || n == "style" || n == "svg" || n == "nav";
}
// Resolve a relative EPUB ZIP resource without allowing traversal outside
// the archive. Relative ../ segments are common for CSS and XHTML images.
std::string resolveEpubResource(const std::string& chapterDir,std::string_view uri) {
  if(uri.empty() || uri.front()=='/' || uri.front()=='\\' ||
     uri.find(':')!=std::string_view::npos ||
     uri.find(static_cast<char>(92))!=std::string_view::npos ||
     uri.find('?')!=std::string_view::npos ||
     uri.find('#')!=std::string_view::npos)return {};
  std::vector<std::string> segments;
  const std::string joined=chapterDir+std::string(uri);
  size_t cursor=0;
  while(cursor<joined.size()) {
    const size_t next=joined.find('/',cursor);
    const auto segment=joined.substr(cursor,next==std::string::npos?
                                            std::string::npos:next-cursor);
    if(segment=="..") {
      if(segments.empty())return {};
      segments.pop_back();
    } else if(!segment.empty() && segment!=".")segments.push_back(segment);
    if(next==std::string::npos)break;
    cursor=next+1;
  }
  if(segments.empty())return {};
  std::string normalized;
  for(const auto& segment:segments) {
    if(!normalized.empty())normalized.push_back('/');
    normalized+=segment;
  }
  return normalized;
}
struct StyledRun {
  std::string text;
  EpdFontFamily::Style style = EpdFontFamily::REGULAR;
};
struct Paragraph {
  std::vector<StyledRun> runs;
  CssTextAlign align = CssTextAlign::Justify;
  bool rtl = false;
  bool heading = false;
  BlockStyle block; // original CrossPoint CSS box style
  std::string imagePath; // EPUB ZIP path, bounded PNG or JPEG resource.
};
struct HtmlCollector {
  // The full upstream ChapterHtmlSlimParser is being integrated separately.
  // This transitional adapter uses the ORIGINAL CrossPoint CSS cascade,
  // rather than interpreting CSS with a Q2-specific parser.
  ZipFile& archive;
  std::string chapterDir;
  CssParser stylesheet{""};
  std::vector<Paragraph> items;
  std::array<CssAncestor, 16> ancestors{};
  struct Scope {
    bool hidden=false, bold=false, italic=false, rtl=false;
    CssTextAlign align=CssTextAlign::Justify;
    bool paragraph=false;
    BlockStyle paragraphBlock{};
    bool heading=false;
    bool stylesheet=false;
    bool pageBreakAfter=false;
    int listKind=0; // 0 none, 1 unordered, 2 ordered
    unsigned nextItemNumber=1;
  };
  std::vector<Scope> scopes;
  Paragraph current;
  std::string cssText;
  int collectingDepth=0;
  size_t collectedBytes=0;
  bool limitHit=false;

  HtmlCollector(ZipFile& zip, const std::string& chapter) : archive(zip) {
    const size_t slash=chapter.find_last_of('/');
    if(slash!=std::string::npos) chapterDir=chapter.substr(0,slash+1);
    scopes.push_back({});
  }
  static std::string_view attribute(const XML_Char** attrs, std::string_view key) {
    if(!attrs)return {};
    for(size_t i=0;attrs[i];i+=2)
      if(attrs[i]==key)return attrs[i+1];
    return {};
  }
  bool addCss(std::string_view content) {
    if(content.empty() || content.size()>256*1024)return false;
    HalFile file(std::tmpfile());
    if(!file || file.write(content.data(),content.size())!=content.size() || !file.seek(0))
      return false;
    return stylesheet.loadFromStream(file)!=CssParser::ParseResult::Error;
  }
  void externalCss(std::string_view uri) {
    const std::string path=resolveEpubResource(chapterDir,uri);
    if(path.empty())return;
    size_t len=0;
    if(!archive.getInflatedFileSize(path.c_str(),&len)||len==0||len>256*1024)return;
    std::unique_ptr<uint8_t,decltype(&std::free)> bytes(
      archive.readFileToMemory(path.c_str(),&len,true),&std::free);
    if(bytes)(void)addCss(std::string_view(reinterpret_cast<const char*>(bytes.get()),len));
  }
  static void XMLCALL start(void* user, const XML_Char* name, const XML_Char** attrs) {
    auto& s=*static_cast<HtmlCollector*>(user);
    const auto n=localName(name);
    const auto& parent=s.scopes.back();
    Scope scope=parent;
    scope.paragraph=false;
    scope.stylesheet=false;
    scope.pageBreakAfter=false;
    if(n=="ol" || n=="ul") {
      scope.listKind=n=="ol"?2:1;
      scope.nextItemNumber=1;
      // Honor EPUB ordered-list start values with bounded numeric parsing.
      if(n=="ol") {
        const auto startValue=attribute(attrs,"start");
        if(!startValue.empty() && startValue.size()<=5) {
          unsigned number=0;
          bool valid=true;
          for(const unsigned char digit:startValue) {
            if(digit<'0' || digit>'9') {valid=false;break;}
            number=number*10+digit-'0';
          }
          if(valid && number>0 && number<=99999)scope.nextItemNumber=number;
        }
      }
    }
    const std::string_view cls=attribute(attrs,"class");
    const std::string_view id=attribute(attrs,"id");
    if(n=="link") {
      const auto rel=attribute(attrs,"rel");
      if(rel=="stylesheet")s.externalCss(attribute(attrs,"href"));
    }
    CssStyle style;
    if(!scope.hidden) {
      const size_t depth=s.scopes.size()-1;
      style=s.stylesheet.resolveStyle(n,cls,id,s.ancestors.data(),
          std::min(depth,s.ancestors.size()));
      const auto inlineCss=attribute(attrs,"style");
      if(!inlineCss.empty())style.applyOver(CssParser::parseInlineStyle(inlineCss));
      if(depth<s.ancestors.size())
        s.ancestors[depth]=CssParser::makeAncestor(n,cls,id);
    }
    scope.hidden=scope.hidden || skipTag(n) || n=="head" || n=="title" ||
      n=="rp" || !attribute(attrs,"hidden").empty() ||
      (style.hasDisplay() && style.display==CssDisplay::None);
    // A stylesheet is captured in head even though head is not visible content.
    scope.stylesheet=(n=="style");
    if(n=="b" || n=="strong")scope.bold=true;
    if(n=="i" || n=="em")scope.italic=true;
    if(style.hasFontWeight())scope.bold=style.fontWeight==CssFontWeight::Bold;
    if(style.hasFontStyle())scope.italic=style.fontStyle==CssFontStyle::Italic;
    if(style.hasTextAlign())scope.align=style.textAlign;
    if(style.hasDirection())scope.rtl=style.direction==CssTextDirection::Rtl;
    const auto dir=attribute(attrs,"dir");
    if(dir=="rtl")scope.rtl=true;
    else if(dir=="ltr")scope.rtl=false;
    if(!scope.hidden && isParagraph(n)) {
      // A new block inside another block must not disappear. Commit the
      // visible parent text before entering a nested paragraph/list/table
      // cell, then restore the parent after the child closes.
      if(s.collectingDepth && !s.current.runs.empty() &&
         s.items.size()<MAX_BLOCKS) {
        s.items.push_back(std::move(s.current));
      }
      scope.paragraph=true;
      s.collectingDepth=static_cast<int>(s.scopes.size());
      s.current=Paragraph{};
      s.current.align=scope.align;
      s.current.rtl=scope.rtl;
      s.current.heading=n.size()==2 && n[0]=='h';
      // Use original CrossPoint block length resolution, not a Q2 CSS parser.
      s.current.block=BlockStyle::fromCssStyle(
          style,27.0f,CssTextAlign::None,TEXT_WIDTH);
      s.current.block.alignment=scope.align;
      s.current.block.textAlignDefined=true;
      s.current.block.isRtl=scope.rtl;
      s.current.block.directionDefined=style.hasDirection() || !dir.empty();
      scope.pageBreakAfter=s.current.block.pageBreakAfter;
      scope.paragraphBlock=s.current.block;
      scope.heading=s.current.heading;
      if(n=="li") {
        // Preserve list structure instead of silently concatenating item text.
        std::string markerText="- ";
        if(scope.listKind==2) {
          const unsigned number=s.scopes.back().nextItemNumber++;
          markerText=std::to_string(number)+". ";
        }
        s.current.runs.push_back({std::move(markerText),EpdFontFamily::REGULAR});
      }
    }
    s.scopes.push_back(scope);
    if(n=="br" && s.collectingDepth && !scope.hidden) {
      // A hard XHTML line break is not a space: commit the current visual
      // line and continue with a new block, retaining inherited styling.
      BlockStyle retained=s.current.block;
      if(!s.current.runs.empty() && s.items.size()<MAX_BLOCKS)
        s.items.push_back(std::move(s.current));
      s.current=Paragraph{};
      s.current.align=scope.align;
      s.current.rtl=scope.rtl;
      retained.pageBreakBefore=false;
      retained.pageBreakAfter=false;
      retained.marginTop=retained.paddingTop=0;
      s.current.block=retained;
    }
    if((n=="img" || n=="image") && !scope.hidden) {
      const auto uri=attribute(attrs,n=="img"?"src":"href");
      // An EPUB image may live in a sibling directory (../images).
      const std::string resolved=resolveEpubResource(s.chapterDir,uri);
      if(!resolved.empty() && s.items.size()<MAX_BLOCKS) {
        const auto ext=resolved.find_last_of('.');
        std::string extension=ext==std::string::npos?"" :resolved.substr(ext);
        std::transform(extension.begin(),extension.end(),extension.begin(),
                       [](unsigned char c){return static_cast<char>(std::tolower(c));});
        if(extension==".png" || extension==".jpg" || extension==".jpeg") {
          if(s.collectingDepth && !s.current.runs.empty()) {
            s.items.push_back(std::move(s.current));
            s.current=Paragraph{};
            s.current.align=scope.align;
            s.current.rtl=scope.rtl;
          }
          Paragraph image;
          image.imagePath=resolved;
          s.items.push_back(std::move(image));
        }
      }
    }
  }
  static void XMLCALL data(void* user, const XML_Char* bytes, int len) {
    auto& s=*static_cast<HtmlCollector*>(user);
    if(len<=0 || s.limitHit)return;
    const Scope& scope=s.scopes.back();
    if(scope.stylesheet && s.cssText.size()+static_cast<size_t>(len)<=256*1024)
      s.cssText.append(bytes,static_cast<size_t>(len));
    if(!s.collectingDepth || scope.hidden)return;
    if(s.collectedBytes+static_cast<size_t>(len)>MAX_TEXT_BYTES) {
      s.limitHit=true;return;
    }
    auto style=EpdFontFamily::REGULAR;
    if(scope.bold)style=static_cast<EpdFontFamily::Style>(style|EpdFontFamily::BOLD);
    if(scope.italic)style=static_cast<EpdFontFamily::Style>(style|EpdFontFamily::ITALIC);
    if(!s.current.runs.empty() && s.current.runs.back().style==style)
      s.current.runs.back().text.append(bytes,static_cast<size_t>(len));
    else s.current.runs.push_back({std::string(bytes,static_cast<size_t>(len)),style});
    s.collectedBytes+=static_cast<size_t>(len);
  }
  static void XMLCALL end(void* user, const XML_Char* name) {
    auto& s=*static_cast<HtmlCollector*>(user);
    if(s.scopes.size()<=1)return;
    const auto scope=s.scopes.back();
    if(localName(name)=="style" && !s.cssText.empty()) {
      (void)s.addCss(s.cssText);
      s.cssText.clear();
    }
    if(scope.paragraph && static_cast<int>(s.scopes.size())-1==s.collectingDepth) {
      bool nonempty=false;
      for(const auto& run:s.current.runs)
        if(run.text.find_first_not_of(" \t\r\n")!=std::string::npos)nonempty=true;
      if(nonempty && s.items.size()<MAX_BLOCKS)
        s.items.push_back(std::move(s.current));
      else if(s.items.size()>=MAX_BLOCKS)s.limitHit=true;
      if(scope.pageBreakAfter && !s.items.empty())
        s.items.back().block.pageBreakAfter=true;
      s.collectingDepth=0;
      // Resume text after a nested <p>, <li>, <td> or <div> rather than
      // discarding the parent's trailing words.
      for(int d=static_cast<int>(s.scopes.size())-2;d>=1;--d) {
        if(!s.scopes[d].paragraph)continue;
        const auto& parent=s.scopes[d];
        s.collectingDepth=d;
        s.current=Paragraph{};
        s.current.align=parent.align;
        s.current.rtl=parent.rtl;
        s.current.heading=parent.heading;
        s.current.block=parent.paragraphBlock;
        s.current.block.pageBreakBefore=false;
        s.current.block.pageBreakAfter=false;
        s.current.block.marginTop=s.current.block.paddingTop=0;
        break;
      }
    }
    s.scopes.pop_back();
  }
};
// Stream ZIP inflation into Expat. A chapter can be several megabytes; holding
// its entire uncompressed XML alongside the CSS, pagination and image buffers
// needlessly spikes peak RAM on the Q2. This adapter uses CrossPoint's ZipFile
// streaming contract and caps both input and collected text.
class ChapterXmlSink final : public Print {
  XML_Parser parser_;
  size_t seen_=0;
  const size_t limit_;
  const books::Q2SocketInput* const yieldInput_;
  bool failed_=false;
  bool yielded_=false;
  XmlRepairPipeline pipeline_;
 public:
  explicit ChapterXmlSink(XML_Parser parser,size_t limit=MAX_XML_BYTES,
                          const books::Q2SocketInput* yieldInput=nullptr)
      :parser_(parser),limit_(limit),yieldInput_(yieldInput) {}
  bool yielded() const {return yielded_;}
  size_t write(uint8_t byte) override {return write(&byte,1);}
  size_t write(const uint8_t* data,size_t len) override {
    if(failed_ || interrupted || !data || len>limit_-seen_ ||
       len>static_cast<size_t>(INT_MAX)) {
      failed_=true;
      return 0;
    }
    if(!len)return 0;
    if(yieldInput_ && seen_%65536u<len && yieldInput_->waitForInput(0)>0) {
      yielded_=true;
      failed_=true;
      return 0;
    }
    seen_+=len;
    const bool fed=pipeline_.push(reinterpret_cast<const char*>(data),len,false,
        [this](const char* d,size_t n){
          return XML_Parse(parser_,d,static_cast<int>(n),XML_FALSE)!=XML_STATUS_ERROR;
        });
    if(!fed) {
      failed_=true;
      return 0;
    }
    return len;
  }
  bool finish() {
    if(failed_ || seen_==0)return false;
    // Flushes repair state held back at the end of the chapter (an unfinished
    // entity, open elements) before the final expat call.
    const bool fed=pipeline_.push(nullptr,0,true,[this](const char* d,size_t n){
      return XML_Parse(parser_,d,static_cast<int>(n),XML_FALSE)!=XML_STATUS_ERROR;
    });
    return fed && XML_Parse(parser_,nullptr,0,XML_TRUE)==XML_STATUS_OK;
  }
};

bool parseChapter(ZipFile& archive,const std::string& bookPath,
                  const std::string& name,std::vector<Paragraph>& out) {
  size_t size=0;
  if(!archive.getInflatedFileSize(name.c_str(),&size)||!size||size>MAX_XML_BYTES) {
    std::fprintf(stderr,"Books: unsupported XHTML chapter length: %s (%zu)\n",name.c_str(),size);
    return false;
  }
  XML_Parser parser=XML_ParserCreateNS(nullptr,'|');
  if(!parser)return false;
  HtmlCollector collector(archive,name);
  XML_SetUserData(parser,&collector);
  XML_SetElementHandler(parser,HtmlCollector::start,HtmlCollector::end);
  XML_SetCharacterDataHandler(parser,HtmlCollector::data);
  ChapterXmlSink sink(parser);
  // CSS <link> callbacks also read from the archive. Do not seek the ZIP
  // currently being inflated: use a separate ZipFile cursor for streaming.
  ZipFile chapterStream(bookPath);
  const bool inflated=chapterStream.readFileToStream(name.c_str(),sink,1024);
  const bool ok=inflated && sink.finish();
  if(!ok)std::fprintf(stderr,"Books: XHTML stream/parse error %s: %s\n",
      name.c_str(),XML_ErrorString(XML_GetErrorCode(parser)));
  XML_ParserFree(parser);
  if(!ok||collector.limitHit||collector.items.empty())return false;
  out=std::move(collector.items);
  return true;
}
class TempCache {
  std::string dir_;
 public:
  TempCache() {
    char dir[]="/tmp/books-epub-XXXXXX";
    if (char* d=mkdtemp(dir)) dir_=d;
  }
  const std::string& path() const { return dir_; }
  ~TempCache() {
    if (dir_.empty()) return;
    // CrossPoint cache owns temporary .items/.spine/.toc and book.bin files.
    // The private directory is only used by this process.
    for (const char* name: {"book.bin","spine.bin.tmp","toc.bin.tmp",
                            ".items.bin"}) {
      std::remove((dir_+"/"+name).c_str());
    }
    // Removal of any remaining entries is intentionally NOT recursive.
    if (rmdir(dir_.c_str()) != 0)
      std::fprintf(stderr,"Books: temporary cache at %s requires cleanup\n",dir_.c_str());
  }
};

struct RenderLine {
  std::unique_ptr<TextBlock> block;
  int y = 0;
};
struct RenderImage {
  books::PngPreview png;
  int x=0,y=0,width=0,height=0;
};
struct RenderPage {
  std::vector<RenderLine> lines;
  std::vector<RenderImage> images;
};
struct DictionaryPage {std::string header;std::vector<std::string> lines;};
class Reader {
  std::string dictionaryWord_;
  std::vector<DictionaryPage> dictionaryPages_;
  int dictionaryPage_=0;
  std::string bookPath_;
  // The ZIP the engine opens: the book itself, or for a .txt its cached EPUB
  // package (TxtPackage.hpp). bookPath_ stays the book's identity.
  std::string openError_;
  std::string packagePath_;
  ZipFile archive_;
  std::unique_ptr<TempCache> temporary_;
  std::unique_ptr<BookMetadataCache> legacyMetadata_;
  HalDisplay display_;
  GfxRenderer renderer_;
  EpdFont bodyFont_;
  books::SmoothGlyphs smoothGlyphs_;  // book text from the fonts' TrueType files
  bool referenceDraw_=false;  // tests: every page the long way (captureGrayPlanes)
  std::vector<uint8_t> cpfontAlpha_;  // the last page's coverage as CrossPoint drew it
  FontDecompressor decompressor_;
  FontCacheManager fontCache_;
  std::unique_ptr<SdCardFont> selectedFont_;
  books::ScriptFontFallback scriptFonts_;
  // Keep the complete upstream EPUB parser/Section lifecycle alive for this
  // book. Books's prior collector remains a fail-safe fallback.
  std::shared_ptr<Epub> upstreamEpub_;
  std::unique_ptr<Section> upstreamSection_;
  int upstreamFontId_=0;
#ifdef BOOKS_HAVE_FREETYPE
  books::EmbeddedBookFont publisherFont_;
  static constexpr int publisherFontBase=3000;
#endif
  books::Typography typography_{};
  books::ReaderPreferences preferences_{};
  std::string typographyNotice_;
  std::vector<RenderPage> pages_;
  // A bounded 3-page 1-bpp raster cache (~45 KB) avoids repeated SD-page
  // decompression, layout painting and glyph lookups when moving back/forward.
  struct ColorImage {
    int x,y,w,h;
    std::vector<uint16_t> pixels;
  };
  struct CachedRaster {
    int spine=-1;
    size_t page=0;
    std::vector<uint8_t> pixels;
    std::vector<uint8_t> alpha,expect;  // smooth text's coverage layer (empty: none)
    std::vector<ColorImage> jpegs;
  };
  std::array<CachedRaster,3> rasterCache_{};
  books::DeviceStatus status_{};  // what the footer last showed
  size_t nextRasterSlot_=0;
  bool lastRenderOk_=true;
  void clearRasterCache() {
    for(auto& item:rasterCache_) {item.spine=-1;item.jpegs.clear();}
  }
  enum class SearchMode {None, Query, Results};
  SearchMode searchMode_=SearchMode::None;
  books::T9Keypad bookKeypad_;
  int bookKey_=books::T9Keypad::Abc;
  std::string bookQuery_;
  std::vector<uint32_t> searchQuery_;
  std::vector<size_t> searchPrefix_;
  std::vector<books::BookSearchMatch> searchMatches_;
  std::unique_ptr<ZipFile> searchArchive_;
  ReaderClock::time_point searchPaint_{},searchHold_{};
  size_t searchFailedSpines_=0;
  uint32_t searchStartOffset_=0;
  size_t searchSelection_=0;
  int searchSpine_=0;
  bool searchRunning_=false;
  bool searchLimit_=false;
  std::optional<books::ReadingPosition> searchOrigin_;
  std::optional<books::BookSearchMatch> searchHighlight_;
  std::vector<books::Highlight> highlights_;
  bool highlightsLoaded_=false;
  std::vector<books::SelectedWord> selectedWords_;
  int selectionAnchor_=-1;
  int selectionFocus_=-1;
  int currentSpine_ = -1;
  size_t currentPage_ = 0;
  bool resumeEnabled_ = false;
  std::unique_ptr<books::ReadingStatistics> readingStats_;
  books::ReadingSession readingSession_;
  std::string statsBookId_,statsBookTitle_;
  int64_t statsPanelCheck_=-1;
  bool statsPanelOn_=true;
  mutable bool positionDirty_=false;
  mutable std::chrono::steady_clock::time_point lastPositionAttempt_{};
  int lineHeight() const { return std::max(22,typography_.size*2); }
  size_t pageCount() const {
    return upstreamSection_?upstreamSection_->pageCount:pages_.size();
  }
  // Smooth book text: each style of a built-in reading family with its
  // TrueType file in .books/fonts/ttf (or BOOKS_TTF_DIR).
  void registerSmoothGlyphs(books::Typography settings,SdCardFont& font,int fontId) {
    const char* slug=books::typographyFamilySlug(settings.family);
    if(!slug || !books::SmoothGlyphs::enabled())return;
    const char* dir=std::getenv("BOOKS_TTF_DIR");
    const std::string root=dir&&*dir?dir:books::typographyRoot()+"/fonts/ttf";
    const EpdFontFamily family=books::sdCardFontFamily(static_cast<uint16_t>(settings.size),font);
    const EpdFontData* regular=family.getData(EpdFontFamily::REGULAR);
    for(auto style:{EpdFontFamily::REGULAR,EpdFontFamily::BOLD,EpdFontFamily::ITALIC,
                    EpdFontFamily::BOLD_ITALIC}) {
      const EpdFontData* data=family.getData(style);
      // A style the family lacks falls back to regular's data: skip it.
      if(!data || (style!=EpdFontFamily::REGULAR && data==regular))continue;
      // The style's own file; a variable font ships one file per slant, so
      // bold uses regular's and bold italic italic's, at weight 700.
      const bool bold=style==EpdFontFamily::BOLD || style==EpdFontFamily::BOLD_ITALIC;
      const auto file=[&](EpdFontFamily::Style s){
        return root+"/"+slug+"-"+books::SmoothGlyphs::styleName(s)+".ttf";
      };
      std::string path=file(style);
      bool own=::access(path.c_str(),R_OK)==0;
      if(!own && bold) {
        path=file(style==EpdFontFamily::BOLD?EpdFontFamily::REGULAR:EpdFontFamily::ITALIC);
        if(::access(path.c_str(),R_OK)!=0)continue;
      } else if(!own)continue;
      const double em=smoothGlyphs_.registerStyle(renderer_,fontId,style,data,path,bold?700:400,own);
      if(em>0)std::fprintf(stderr,"Books smooth glyphs: %s %s at %.2f px em, tops %+.2f px\n",slug,
                           books::SmoothGlyphs::styleName(style),em,smoothGlyphs_.lastTopDiff());
      else std::fprintf(stderr,"Books smooth glyphs: %s %s kept 2-bit (no matching TrueType)\n",slug,
                        books::SmoothGlyphs::styleName(style));
    }
  }
  // After the grey passes: CrossPoint's glyphs that have TrueType are painted
  // out, then drawn again from TrueType at their own pen positions.
  template<typename PagePtr>
  void drawSmoothGlyphs(const PagePtr& page) {
    if(smoothGlyphs_.empty())return;
    if(referenceDraw_) {  // for smoothGlyphAgreement
      cpfontAlpha_.resize(HalDisplay::PIXELS);
      if(!display_.currentAlpha(cpfontAlpha_.data()))cpfontAlpha_.clear();
    }
    renderer_.setGlyphHook(&smoothGlyphs_,GfxRenderer::GlyphHookMode::Erase);
    page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
    renderer_.setGlyphHook(&smoothGlyphs_,GfxRenderer::GlyphHookMode::Draw);
    page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
    renderer_.setGlyphHook(nullptr,GfxRenderer::GlyphHookMode::Off);
  }
  int fontIdForTypography(books::Typography value) const {
    return 1000+static_cast<int>(value.family)*7+(value.size-8);
  }
  ReaderRenderSpec upstreamSpec() const {
    return books::makeReaderRenderSpec(preferences_,upstreamFontId_,
        static_cast<uint16_t>(375),static_cast<uint16_t>(BOTTOM-TOP));
  }
  static std::string stateCacheDir() {
    const char* state=std::getenv("BOOKS_STATE_DIR");
    struct stat cardDir{};
    const bool cardMounted=::stat(books::appDir(),&cardDir)==0 &&
                          S_ISDIR(cardDir.st_mode);
    const std::string base=state&&*state?state:
                           (cardMounted?books::appDir():"/tmp");
    return base+"/cache";
  }
  static std::string resolvePackage(const std::string& book,std::string& openError) {
    const bool html=books::isHtmlFilename(book);
    const bool markdown=books::isMarkdownFilename(book);
    const bool mobi=books::isMobiFilename(book);
    if(!html && !markdown && !mobi && !books::isTxtFilename(book))return book;
    ::mkdir(stateCacheDir().c_str(),0755);
    std::string error;
    std::string package=html?books::packageHtmlBook(book,stateCacheDir(),error):
                             markdown?books::packageMarkdownBook(book,stateCacheDir(),error):
                             mobi?books::packageMobiBook(book,stateCacheDir(),error):
                             books::packageTxtBook(book,stateCacheDir(),error);
    if(package.empty()) {openError=error.empty()?"Import failed":error;std::fprintf(stderr,"Books: %s: %s\n",html?"HTML":markdown?"Markdown":mobi?"MOBI/PRC":"TXT",openError.c_str());}
    return package;
  }
  std::string upstreamCachePath() const {
    struct stat st{};
    (void)::stat(bookPath_.c_str(),&st);
    uint64_t hash=14695981039346656037ull;
    const auto mix=[&](uint64_t value) {
      for(int i=0;i<8;++i){hash^=(value>>(8*i))&255u;hash*=1099511628211ull;}
    };
    for(unsigned char byte:bookPath_){hash^=byte;hash*=1099511628211ull;}
    mix(static_cast<uint64_t>(st.st_size));
    mix(static_cast<uint64_t>(st.st_mtime));
    if(books::isHtmlFilename(bookPath_) || books::isMarkdownFilename(bookPath_) || books::isMobiFilename(bookPath_))
      for(unsigned char byte:packagePath_) {hash^=byte;hash*=1099511628211ull;}
    // CJK font coverage changes line measurement and pagination. Never reuse
    // Section layout cache from a Latin-only build after enabling CJK.
    mix(0x434a4b01ull);
    mix(static_cast<uint64_t>(scriptFonts_.coverageMask()));
    // RD-05: a user font slot's file can change between sessions; pages laid
    // out with another file under the same slot must not be reused.
    for(int f=static_cast<int>(books::Typography::Family::User1);
        f<static_cast<int>(books::Typography::Family::Count);++f)
      for(int size=8;size<=14;++size)
        for(unsigned char byte:books::typographyFontIdentity({static_cast<books::Typography::Family>(f),size})) {
          hash^=byte;hash*=1099511628211ull;
        }
    const char* state=std::getenv("BOOKS_STATE_DIR");
    struct stat cardDir{};
    const bool cardMounted=::stat(books::appDir(),&cardDir)==0 &&
                          S_ISDIR(cardDir.st_mode);
    const std::string base=state&&*state?state:
                           (cardMounted?books::appDir():"/tmp");
    const std::string cache=base+"/cache";
    Storage.mkdir(cache.c_str());
    char folder[44];
    std::snprintf(folder,sizeof(folder),"book-%016llx",
                  static_cast<unsigned long long>(hash));
    return cache+"/"+folder;
  }
  static bool extractUpstreamImage(void* context,const char* source,const char* dest) {
    auto* self=static_cast<Reader*>(context);
    if(!self || !self->upstreamEpub_ || !source || !dest)return false;
    HalFile out;
    if(!Storage.openFileForWrite("BOOKS",dest,out))return false;
    const bool ok=self->upstreamEpub_->readItemContentsToStream(source,out,4096);
    out.close();
    if(!ok)Storage.remove(dest);
    return ok;
  }
  void selectPublisherFont() {
#ifdef BOOKS_HAVE_FREETYPE
    const int fallback=fontIdForTypography(typography_);
    const int publisherFontId=publisherFontBase+fallback;
    renderer_.removeFont(publisherFontId);
    upstreamFontId_=fallback;
    if(!upstreamEpub_ || !preferences_.embeddedStyle || !preferences_.bookFonts) {
      publisherFont_.release();
      return;
    }
    publisherFont_.scan(packagePath_);
    if(!publisherFont_.use(static_cast<unsigned>(typography_.size))) {
      publisherFont_.release();
      return;
    }
    renderer_.insertFont(publisherFontId,publisherFont_.family(static_cast<uint16_t>(typography_.size)));
    renderer_.addFallbackFont(publisherFontId,fallback);
    for(size_t i=0;i<books::scriptFontSpecs.size();++i)
      if(scriptFonts_.hasScript(i))renderer_.addFallbackFont(publisherFontId,400+static_cast<int>(i));
    upstreamFontId_=publisherFontId;
#endif
  }
  bool useTypography(books::Typography settings) {
    if(!books::validTypography(settings))return false;
    auto next=std::make_unique<SdCardFont>();
    if(!next->load(books::typographyFontPath(settings).c_str()) ||
       !next->getEpdFont()) {
      if(settings.family!=books::Typography::Family::Sans || settings.size!=12)
        return false;
      next.reset();
    }
    // Drop SD glyph registrations BEFORE their owning font handles. Rebuild
    // this size's script-coverage index without loading font bitmaps into RAM.
    scriptFonts_.clear(renderer_);
    smoothGlyphs_.clear();  // its keys are the old font's data
    renderer_.removeFont(1);
    if(upstreamFontId_) {
      renderer_.removeFont(upstreamFontId_);
      renderer_.removeFont(fontIdForTypography(typography_));
    }
    const int nextFontId=fontIdForTypography(settings);
    if(next && next->getEpdFont()) {
      renderer_.insertFont(1,books::sdCardFontFamily(static_cast<uint16_t>(settings.size),*next));
      renderer_.registerSdCardFont(1,next.get());
      renderer_.insertFont(nextFontId,books::sdCardFontFamily(static_cast<uint16_t>(settings.size),*next));
      renderer_.registerSdCardFont(nextFontId,next.get());
    } else {
      renderer_.insertFont(1,EpdFontFamily(12,&bodyFont_));
      renderer_.insertFont(nextFontId,EpdFontFamily(12,&bodyFont_));
    }
    if(next && next->getEpdFont())registerSmoothGlyphs(settings,*next,nextFontId);
    selectedFont_=std::move(next);
    upstreamFontId_=nextFontId;
    scriptFonts_.load(renderer_,settings.size,{1,nextFontId});
    menuLanguageFont.attach(renderer_,kUiFontSlot);
    typography_=settings;
    selectPublisherFont();
    clearRasterCache();
    return true;
  }

  bool beginNextPage(int& y) {
    if (pages_.size() >= MAX_PAGES_PER_SPINE) return false;
    pages_.emplace_back();
    y=TOP;
    return true;
  }
  bool paginate(const std::vector<Paragraph>& paragraphs) {
    pages_.clear();
    pages_.emplace_back();
    int y=TOP;
    size_t totalLines=0;
    size_t totalImages=0;
    bool pageLimitReached=false;
    for (const auto& p:paragraphs) {
      if(p.block.pageBreakBefore &&
         (!pages_.back().lines.empty() || !pages_.back().images.empty()) &&
         !beginNextPage(y))return false;
      y+=std::clamp<int>(p.block.topInset(),0,48);
      if(y>=BOTTOM && (!pages_.back().lines.empty() ||
         !pages_.back().images.empty()) && !beginNextPage(y))return false;
      if(!p.imagePath.empty()) {
        size_t bytes=0;
        if(!archive_.getInflatedFileSize(p.imagePath.c_str(),&bytes) ||
           bytes==0 || bytes>4u*1024u*1024u)continue;
        std::unique_ptr<uint8_t,decltype(&std::free)> resource(
          archive_.readFileToMemory(p.imagePath.c_str(),&bytes,false),&std::free);
        books::PngPreview png;
        if(!resource)continue;
        const size_t dot=p.imagePath.find_last_of('.');
        std::string extension=dot==std::string::npos?"" :p.imagePath.substr(dot);
        std::transform(extension.begin(),extension.end(),extension.begin(),
                       [](unsigned char c){return static_cast<char>(std::tolower(c));});
        const bool loaded=extension==".png"?
            books::decodePngPreview(resource.get(),bytes,png):
            books::decodeJpegPreview(resource.get(),bytes,png);
        if(!loaded)continue;
        const int width=std::min<int>(TEXT_WIDTH,png.width);
        const int height=std::max<int>(1,static_cast<int>(
          static_cast<int64_t>(png.height)*width/png.width));
        const int fitH=std::min(height,BOTTOM-TOP);
        const int fitW=std::max<int>(1,static_cast<int>(
          static_cast<int64_t>(width)*fitH/height));
        if(y+fitH>BOTTOM && !pages_.back().lines.empty() &&
           !beginNextPage(y))return false;
        if(y+fitH>BOTTOM && !pages_.back().images.empty() &&
           !beginNextPage(y))return false;
        pages_.back().images.push_back({
          std::move(png),LEFT+(TEXT_WIDTH-fitW)/2,y,fitW,fitH});
        ++totalImages;
        y+=fitH+8;
        continue;
      }
      BlockStyle block=p.block;
      block.alignment=p.align;
      block.textAlignDefined=true;
      block.isRtl=p.rtl;
      ParsedText layout(false,false,block,0);
      std::string pending;
      EpdFontFamily::Style pendingStyle=EpdFontFamily::REGULAR;
      // One word may cross inline span boundaries: preserve style runs without
      // converting any UTF-8 bytes or collapsing the whole chapter to ASCII.
      const auto flush=[&]() {
        if(!pending.empty())layout.addWord(std::move(pending),pendingStyle);
        pending.clear();
      };
      for(const auto& run:p.runs) {
        for(const unsigned char ch:run.text) {
          if(ch==' '||ch=='\t'||ch=='\r'||ch=='\n')flush();
          else {
            if(!pending.empty()&&run.style!=pendingStyle)flush();
            pendingStyle=run.style;
            pending.push_back(static_cast<char>(ch));
          }
        }
      }
      flush();
      if (layout.hadDroppedWords()) return false;
      const int inset=std::clamp<int>(block.totalHorizontalInset(),0,96);
      layout.layoutAndExtractLines(renderer_,1,
          static_cast<uint16_t>(TEXT_WIDTH-inset),
          [&](std::unique_ptr<TextBlock> line,uint32_t) {
            if (!line || !line->valid() || pages_.size() > MAX_PAGES_PER_SPINE) return;
            if (y + lineHeight() > BOTTOM && !beginNextPage(y)) {
              pageLimitReached=true;
              return;
            }
            pages_.back().lines.push_back({std::move(line),y});
            y+=lineHeight();
            ++totalLines;
          });
      if (pageLimitReached) {
        std::fputs("Books: chapter exceeds the bounded page cache\n",stderr);
        return false;
      }
      y+=std::clamp<int>(p.block.bottomInset(),0,48);
      y+=p.heading?12:8;
      if(p.block.pageBreakAfter &&
         (!pages_.back().lines.empty() || !pages_.back().images.empty()) &&
         !beginNextPage(y))return false;
    }
    if (pages_.size()>1 && pages_.back().lines.empty() &&
        pages_.back().images.empty()) pages_.pop_back();
    if (pages_.empty() || (!totalLines && !totalImages)) return false;
    return true;
  }
  bool loadLegacyMetadata() {
    temporary_=std::make_unique<TempCache>();
    if (temporary_->path().empty()) {
      std::fputs("Books: cannot create temporary cache\n",stderr);return false;
    }
    if (!archive_.loadAllFileStatSlims()) {
      std::fputs("Books: cannot index EPUB ZIP\n",stderr);return false;
    }
    size_t size=0;
    if (!archive_.getInflatedFileSize("META-INF/container.xml",&size) ||
        size>MAX_XML_BYTES || !size) return false;
    ContainerParser container(size);
    if (!container.setup() ||
        !archive_.readFileToStream("META-INF/container.xml",container,512) ||
        container.fullPath.empty()) return false;
    if (container.fullPath.front()=='/' ||
        container.fullPath.find("..")!=std::string::npos) return false;
    const std::string opfPath=container.fullPath;
    if (!archive_.getInflatedFileSize(opfPath.c_str(),&size) ||
        size>MAX_XML_BYTES || !size) return false;
    std::string opfDir;
    const auto slash=opfPath.find_last_of('/');
    if(slash!=std::string::npos) opfDir=opfPath.substr(0,slash+1);
    legacyMetadata_=std::make_unique<BookMetadataCache>(temporary_->path());
    if(!legacyMetadata_->beginWrite() || !legacyMetadata_->beginContentOpfPass())return false;
    BookMetadataCache::BookMetadata info;
    {
      ContentOpfParser opf(temporary_->path(),opfDir,size,legacyMetadata_.get(),false);
      if(!opf.setup() || !archive_.readFileToStream(opfPath.c_str(),opf,1024))return false;
      info.title=opf.title;
      info.author=opf.author;
      info.language=opf.language;
      info.coverItemHref=opf.coverItemHref;
      info.textReferenceHref=opf.textReferenceHref;
    }
    return legacyMetadata_->endContentOpfPass() &&
           legacyMetadata_->beginTocPass() && legacyMetadata_->endTocPass() &&
           legacyMetadata_->endWrite() && legacyMetadata_->buildBookBin(packagePath_,info) &&
           legacyMetadata_->load() && legacyMetadata_->getSpineCount()>0;
  }
  BookMetadataCache& metadata() const {
    return upstreamEpub_?upstreamEpub_->getBookMetadataCache():*legacyMetadata_;
  }
 public:
  explicit Reader(std::string path):
      bookPath_(std::move(path)),packagePath_(resolvePackage(bookPath_,openError_)),archive_(packagePath_),
      renderer_(display_),
      bodyFont_(&notosans_12_regular),
      fontCache_(renderer_.getFontMap(),renderer_.getSdCardFonts(),renderer_.getTtfFonts()),
      smoothGlyphs_(display_) {}
  ~Reader() {
    // A layout cut short by the exit is not a page to keep: drop that build
    // instead of suspending it, which would cache its pages.
    if(upstreamSection_ && bookslayout::layoutAborted())upstreamSection_->abandonBuild();
    if(readingStats_) {
      finishReadingStatistics();
      (void)readingStats_->save(true);
    }
    flushPosition();
    ImageBlock::setExtractor(nullptr,nullptr);
  }
  const std::string& openError() const {return openError_;}
  bool open(bool resumeOnOpen=false) {
    if(packagePath_.empty())return false;
    openError_="Reader initialization failed";
    (void)books::loadReaderPreferences(preferences_);
    // These are unmodified upstream CrossPoint layout/render sources.
    display_.begin();
    renderer_.setOrientation(GfxRenderer::LandscapeCounterClockwise);
    renderer_.begin();
    books::applyThemePalette(display_);  // Q2 Pod's page colours, when it gives them
    books::UiText::instance().setThemeFace(books::uiTextFace());
    renderer_.insertFont(1,EpdFontFamily(12,&bodyFont_));
    // UI font is always fixed; book typography updates must not touch it.
    renderer_.insertFont(2,EpdFontFamily(12,&bodyFont_));
    if (!decompressor_.init()) return false;
    fontCache_.setFontDecompressor(&decompressor_);
    renderer_.setFontCacheManager(&fontCache_);
    books::Typography savedType;
    if(!books::loadTypography(savedType)) {
      (void)useTypography(typography_);
    } else if(!(savedType.size=books::nearestTypographySize(savedType)) || !useTypography(savedType)) {
      typographyNotice_="Selected font file missing";
      (void)useTypography(typography_);
    }
    std::printf("Books typeface: %s %dpt%s\n",
        books::typographyFamilyName(typography_.family).c_str(),typography_.size,
        typographyNotice_.empty()?"":" (saved font unavailable; fallback)");
    std::printf("Books font source: %s\n",
        selectedFont_?"original CrossPoint extended cpfont":"built-in emergency font");
    const char* requestedEngine=std::getenv("BOOKS_ENGINE");
    if(!requestedEngine || std::strcmp(requestedEngine,"legacy")!=0) {
      auto candidate=std::make_shared<Epub>(packagePath_,upstreamCachePath());
      if(candidate->load(true,false)) {
        upstreamEpub_=std::move(candidate);
        selectPublisherFont();
        ImageBlock::setExtractor(this,&Reader::extractUpstreamImage);
      } else std::fprintf(stderr,
          "Books: original Section unavailable; using legacy collector\n");
    }
    if(!upstreamEpub_ && !loadLegacyMetadata()){openError_="Cannot load EPUB index";std::fprintf(stderr,"Books: %s\n",openError_.c_str());return false;}
    const auto& info=metadata().coreMetadata;
    std::printf("Books EPUB: %s — %s | %d spine entries\n",
        info.title.c_str(),info.author.c_str(),metadata().getSpineCount());
    // Load the saved chapter first; the old startup rendered spine 0 and
    // immediately discarded it when resume opened a later chapter.
    books::ReadingPosition saved{};
    const bool hasSaved=resumeOnOpen &&
        books::loadReadingPosition(bookPath_,saved) &&
        saved.spine>=0 && saved.spine<metadata().getSpineCount();
    const int firstSpine=hasSaved?saved.spine:0;
    bool loaded=loadSpine(firstSpine,1);
    if(!loaded && firstSpine!=0)loaded=loadSpine(0,1);
    if(!loaded){openError_="No readable pages";std::fprintf(stderr,"Books: %s\n",openError_.c_str());return false;}
    openError_.clear();
    if(resumeOnOpen) {
      resumeEnabled_=true;
      if(hasSaved && currentSpine_==saved.spine && pageCount()>0)
        placeSavedPosition(saved);
      positionDirty_=false;
      lastPositionAttempt_=std::chrono::steady_clock::now();
    }
    return true;
  }
  void enableResume() {
    resumeEnabled_=true;
    books::ReadingPosition saved;
    if(!books::loadReadingPosition(bookPath_,saved))return;
    if(!loadSpine(saved.spine,1) || currentSpine_!=saved.spine) {
      (void)loadSpine(0,1);
      return;
    }
    placeSavedPosition(saved);
    positionDirty_=false;
    lastPositionAttempt_=std::chrono::steady_clock::now();
  }
  // The place to save: the page, and what names its content for another
  // engine or a later layout (see books::ReadingPosition).
  books::ReadingPosition currentPosition() const {
    books::ReadingPosition position{currentSpine_,currentPage_};
    if(upstreamSection_) {
      position.engine='o';
      if(auto offset=upstreamSection_->getVisibleTextOffsetForPage(
           static_cast<uint16_t>(currentPage_)))position.textOffset=*offset;
      const size_t total=std::max<size_t>(pageCount(),upstreamSection_->estimatedTotalPages());
      if(total)position.fractionPpm=static_cast<uint32_t>(
          static_cast<uint64_t>(currentPage_)*1000000u/total);
    } else if(!pages_.empty()) {
      position.engine='l';
      position.fractionPpm=static_cast<uint32_t>(
          static_cast<uint64_t>(currentPage_)*1000000u/pages_.size());
    }
    return position;
  }
  // currentSpine_ is the saved chapter: put currentPage_ on the saved content.
  // The original engine finds its own pages by exact text offset; across an
  // engine fallback (a full card, a chapter it cannot lay out) the page index
  // names other content, so the chapter fraction places it instead.
  void placeSavedPosition(const books::ReadingPosition& saved) {
    const int spine=currentSpine_;
    if(upstreamSection_ && saved.engine=='o' && saved.textOffset>0) {
      while(!interrupted && upstreamSection_ && currentSpine_==spine &&
            upstreamSection_->isBuilding() &&
            !upstreamSection_->buildReachedVisibleTextOffset(saved.textOffset))
        (void)buildNextPages(2);
      if(upstreamSection_ && currentSpine_==spine) {
        if(auto page=upstreamSection_->getPageForVisibleTextOffset(saved.textOffset)) {
          currentPage_=std::min<size_t>(*page,pageCount()-1);
          return;
        }
      }
    }
    if(upstreamSection_ && saved.engine=='l') {
      const auto target=[&] {
        const size_t total=std::max<size_t>(pageCount(),upstreamSection_->estimatedTotalPages());
        return static_cast<size_t>(static_cast<uint64_t>(saved.fractionPpm)*total/1000000u);
      };
      while(!interrupted && upstreamSection_ && currentSpine_==spine &&
            upstreamSection_->isBuilding() && pageCount()<=target())
        (void)buildNextPages(2);
      if(upstreamSection_ && currentSpine_==spine && pageCount()>0) {
        currentPage_=std::min(target(),pageCount()-1);
        return;
      }
    }
    if(!upstreamSection_ && saved.engine=='o' && !pages_.empty()) {
      currentPage_=std::min<size_t>(
          static_cast<uint64_t>(saved.fractionPpm)*pages_.size()/1000000u,pages_.size()-1);
      return;
    }
    // Same engine without an anchor, or a version 1 file: the page itself.
    while(!interrupted && currentSpine_==spine && pageCount()<=saved.page && isBuilding())
      (void)buildNextPages(1);
    if(currentSpine_==spine && pageCount()>0)
      currentPage_=std::min(saved.page,pageCount()-1);
  }
  void persistPosition(bool force=false) const {
    if(!resumeEnabled_ || currentSpine_<0 || searchOrigin_)return;
    positionDirty_=true;
    const auto now=std::chrono::steady_clock::now();
    if(!force && lastPositionAttempt_.time_since_epoch().count()!=0 &&
       now-lastPositionAttempt_<positionSaveInterval)return;
    // Rate-limit retries too. A removed or read-only card should not cause
    // immediate repeated writes. The dirty position survives a failed attempt.
    lastPositionAttempt_=now;
    if(books::saveReadingPosition(bookPath_,currentPosition())) {
      positionDirty_=false;
      (void)books::saveShelfProgress(bookPath_,bookProgressPpm());
    }
  }
  ReaderClock::time_point nextPositionFlush() const {
    return positionDirty_?lastPositionAttempt_+positionSaveInterval:
                          ReaderClock::time_point::max();
  }
  void flushPosition(bool force=true) const {
    if(positionDirty_)persistPosition(force);
  }
  bool configureTypography(books::Typography requested) {
    if(!books::validTypography(requested))return false;
    if(requested.family==typography_.family && requested.size==typography_.size)return true;
    const auto previous=typography_;
    const int spine=currentSpine_;
    const size_t page=currentPage_;
    const auto offset=upstreamSection_?
      upstreamSection_->getVisibleTextOffsetForPage(
        static_cast<uint16_t>(currentPage_)):std::nullopt;
    if(!useTypography(requested)) {
      typographyNotice_="Font file not installed";
      return false;
    }
    if(spine>=0 && (!loadSpine(spine,1) || currentSpine_!=spine)) {
      (void)useTypography(previous);
      (void)loadSpine(spine,1);
      typographyNotice_="Could not repaginate";
      return false;
    }
    if(spine>=0 && pageCount()) {
      if(upstreamSection_ && offset) {
        while(upstreamSection_->isBuilding() &&
              !upstreamSection_->buildReachedVisibleTextOffset(*offset)) {
          if(!upstreamSection_->buildSomeMore(2))break;
        }
        currentPage_=upstreamSection_->getPageForVisibleTextOffset(*offset)
            .value_or(static_cast<uint16_t>(std::min(page,pageCount()-1)));
      } else currentPage_=std::min(page,pageCount()-1);
    }
    if(!books::saveTypography(typography_))
      typographyNotice_="Settings not saved to SD";
    else typographyNotice_.clear();
    persistPosition();
    return true;
  }
  books::ShelfDetails shelfDetails() const {
    return {metadata().coreMetadata.title,metadata().coreMetadata.author};
  }
  // Refresh old SD cards on return from a book, including those that only
  // have a legacy black-and-white cover.
  bool cacheShelfCover() {
    if(!books::isEpubFilename(bookPath_))return false;
    books::FlowCover cover;
    if(books::loadFlowCover(bookPath_,cover))return true;
    books::PngPreview decoded;
    return books::readEpubCover(archive_,metadata().coreMetadata.coverItemHref,decoded) &&
           books::makeColorCover(decoded,cover) && books::saveFlowCover(bookPath_,cover);
  }

  books::Typography typography() const {return typography_;}
  books::ReaderPreferences preferences() const {return preferences_;}
  size_t chapterCount() const {
    if(upstreamEpub_ && upstreamEpub_->getTocItemsCount()>0)
      return static_cast<size_t>(upstreamEpub_->getTocItemsCount());
    return static_cast<size_t>(metadata().getSpineCount());
  }
  size_t currentPageIndex() const {return currentPage_;}
  int currentChapter() const {
    if(upstreamEpub_ && upstreamEpub_->getTocItemsCount()>0 &&
       upstreamSection_) {
      const int item=upstreamSection_->getTocIndexForPage(
        static_cast<int>(currentPage_));
      if(item>=0 && item<upstreamEpub_->getTocItemsCount())return item;
    }
    return currentSpine_;
  }
  size_t currentPage() const {return currentPage_;}
  std::string chapterName(size_t index) {
    if(index>=chapterCount())return {};
    if(upstreamEpub_ && upstreamEpub_->getTocItemsCount()>0)
      return upstreamEpub_->getTocItem(static_cast<int>(index)).title;
    const auto entry=metadata().getSpineEntry(static_cast<int>(index));
    std::string title=entry.href;
    const size_t slash=title.find_last_of('/');
    if(slash!=std::string::npos)title.erase(0,slash+1);
    const size_t ext=title.find_last_of('.');
    if(ext!=std::string::npos)title.resize(ext);
    return title;
  }
  bool goToChapter(int chapter) {
    if(chapter<0||static_cast<size_t>(chapter)>=chapterCount())return false;
    if(upstreamEpub_ && upstreamEpub_->getTocItemsCount()>0) {
      const auto item=upstreamEpub_->getTocItem(chapter);
      if(item.spineIndex<0)return false;
      if(!loadSpine(item.spineIndex,1))return false;
      if(upstreamSection_ && !item.anchor.empty()) {
        auto target=upstreamSection_->findAnchor(item.anchor);
        while(!target && upstreamSection_->isBuilding()) {
          if(!upstreamSection_->buildSomeMore(2))break;
          target=upstreamSection_->findAnchor(item.anchor);
        }
        if(target && *target<pageCount())currentPage_=*target;
      }
    } else if(!loadSpine(chapter,1))return false;
    persistPosition();return true;
  }
  // Sync uses the original CrossPoint XPath/visible-text mapper. Never
  // translate a remote page number directly: each device repaginates EPUBs.
  std::string syncDocumentHash() const {
    return books::koReaderPartialMd5(bookPath_);
  }
  // M4: the conflict the last push or pull found (Server ahead on a push,
  // behind on a pull); the card app asks which position to keep.
  struct SyncConflictState {
    books::SyncConflict kind=books::SyncConflict::None;
    books::RemoteProgress remote;
    float local=0;
  };
 private:
  SyncConflictState syncConflict_;
  books::PopupBox popup_;
  static constexpr int kTextPopup=331,kHintY=258;  // a pop-up of text; a hint at the page's foot
 public:
  const SyncConflictState& syncConflict() const {return syncConflict_;}
  void clearSyncConflict() {syncConflict_={};}
  // This page as a KOReader position (XPath and percentage).
  bool localSyncPosition(books::RemoteProgress& local) {
    if(!upstreamEpub_ || !upstreamSection_)return false;
    // The share read is exact only once the chapter's pages are all counted;
    // past three seconds an estimate has to do.
    const auto patience=ReaderClock::now()+std::chrono::seconds(3);
    while(!interrupted && isBuilding() && ReaderClock::now()<patience)(void)buildNextPages(4);
    if(!upstreamSection_)return false;
    CrossPointPosition position{};
    position.spineIndex=currentSpine_;
    position.pageNumber=static_cast<int>(currentPage_);
    // A chapter still being laid out has more pages than are there yet.
    position.totalPages=static_cast<int>(std::max<size_t>({1,pageCount(),upstreamSection_->estimatedTotalPages()}));
    if(auto offset=upstreamSection_->getVisibleTextOffsetForPage(
         static_cast<uint16_t>(currentPage_))) {
      position.visibleTextOffset=*offset;
      position.hasVisibleTextOffset=true;
    }
    const auto mapped=ProgressMapper::toSavedProgress(upstreamEpub_,position);
    if(mapped.xpath.empty())return false;
    // The last page is the whole book: other apps count 100 % as finished.
    local={mapped.xpath,atBookEnd()?1.f:std::clamp(mapped.percentage,0.f,1.f),true,{}};
    return true;
  }
  // Upload this page. With |force| false, a server further on (another
  // device read ahead) is not overwritten: the conflict is kept instead.
  bool pushReadingSync(bool force=false) {
    syncConflict_={};
    const auto config=books::loadConnectedConfig();
    if(!config.syncConfigured() || !upstreamEpub_ || !upstreamSection_) {
      typographyNotice_="Set up sync in Online";
      return false;
    }
    const auto hash=syncDocumentHash();
    if(hash.empty()) {
      typographyNotice_="Cannot hash EPUB";
      return false;
    }
    books::RemoteProgress local{};
    if(!localSyncPosition(local)) {
      typographyNotice_="Cannot map text position";
      return false;
    }
    std::string error;
    if(!force) {
      books::RemoteProgress remote{};
      if(!books::pullKoreaderProgress(config,hash,remote,error)) {
        typographyNotice_="Sync check: "+error;
        return false;
      }
      if(books::syncConflict(remote,local.progress,local.percentage)==books::SyncConflict::ServerAhead) {
        syncConflict_={books::SyncConflict::ServerAhead,remote,local.percentage};
        typographyNotice_="Remote ahead. Pull first.";
        return false;
      }
    }
    if(!books::pushKoreaderProgress(config,hash,local,error)) {
      typographyNotice_="Sync upload: "+error;
      return false;
    }
    typographyNotice_="Progress uploaded";
    return true;
  }
  // Go to the server's position. With |force| false, a server behind this
  // page (an older position) is not applied: the conflict is kept instead.
  bool pullReadingSync(bool force=false) {
    syncConflict_={};
    const auto config=books::loadConnectedConfig();
    if(!config.syncConfigured() || !upstreamEpub_ || !upstreamSection_) {
      typographyNotice_="Set up sync in Online";
      return false;
    }
    const auto hash=syncDocumentHash();
    if(hash.empty()) {
      typographyNotice_="Cannot hash EPUB";
      return false;
    }
    books::RemoteProgress remote{};
    std::string error;
    if(!books::pullKoreaderProgress(config,hash,remote,error)) {
      typographyNotice_="Sync download: "+error;
      return false;
    }
    if(!remote.exists) {
      typographyNotice_="No remote progress";
      return false;
    }
    books::RemoteProgress local{};
    if(!force && localSyncPosition(local) &&
       books::syncConflict(remote,local.progress,local.percentage)==books::SyncConflict::ServerBehind) {
      syncConflict_={books::SyncConflict::ServerBehind,remote,local.percentage};
      typographyNotice_="Remote is behind";
      return false;
    }
    return applyRemoteProgress(remote);
  }
  bool applyRemoteProgress(const books::RemoteProgress& remote) {
    if(books::progressIsShare(remote.progress)) {
      // Only how far the book was read (Koona Books): that share of the text.
      if(!goToBookPpm(static_cast<uint32_t>(std::lround(std::clamp(remote.percentage,0.f,1.f)*1e6f)))) {
        typographyNotice_="Could not open synced position";
        return false;
      }
      typographyNotice_="Synced by percentage";
      return true;
    }
    SavedProgressPosition saved{remote.progress,remote.percentage};
    const auto mapped=ProgressMapper::toCrossPoint(
        upstreamEpub_,saved,renderer_,currentSpine_,
        static_cast<int>(pageCount()));
    // Do not apply rough percentage estimates as though they were exact
    // KOReader positions. A font or screen size change shifts page numbers.
    if(!mapped.hasResolvedSpineIndex ||
       (!mapped.hasVisibleTextOffset && !mapped.hasMappedPage) ||
       mapped.spineIndex<0 ||
       mapped.spineIndex>=metadata().getSpineCount()) {
      typographyNotice_="Remote text location unsupported";
      return false;
    }
    if(!goToBookmark({mapped.spineIndex,
           static_cast<size_t>(std::max(0,mapped.pageNumber)),
           mapped.hasVisibleTextOffset?mapped.visibleTextOffset:0u})) {
      typographyNotice_="Could not open synced position";
      return false;
    }
    clearRasterCache();
    persistPosition(true);
    typographyNotice_="Remote position applied";
    return true;
  }
  // One chapter's text and element paths, read as in-book search reads it.
  bool readChapterText(ZipFile& zip,int spine,books::ChapterText& text) {
    const auto item=upstreamEpub_->getSpineItem(spine);
    size_t bytes=0;
    if(!zip.getInflatedFileSize(item.href.c_str(),&bytes) || !bytes || bytes>MAX_SEARCH_XML_BYTES)return false;
    std::unique_ptr<XML_ParserStruct,decltype(&XML_ParserFree)> parser(XML_ParserCreate(nullptr),&XML_ParserFree);
    if(!parser)return false;
    text.attach(parser.get());
    ChapterXmlSink sink(parser.get(),MAX_SEARCH_XML_BYTES);
    return zip.readFileToStream(item.href.c_str(),sink,4096,true) && sink.finish() && text.usable();
  }
  // Reading settings -> Sync highlights: exchanges this book's highlights with
  // Kavita (KavitaHighlights.hpp). Adds on both sides, removes on neither.
  bool syncHighlights() {
    const auto config=books::loadConnectedConfig();
    if(!config.syncConfigured()) {typographyNotice_="Set up sync in Online";return false;}
    const auto server=books::kavitaServer(config.syncUrl);
    if(!server.valid()) {typographyNotice_="Highlights need a Kavita server";return false;}
    if(!upstreamEpub_ || packagePath_!=bookPath_) {typographyNotice_="Only EPUB highlights sync";return false;}
    const auto hash=syncDocumentHash();
    if(hash.empty()) {typographyNotice_="Cannot hash EPUB";return false;}
    books::KavitaClient kavita(server);
    books::KavitaBook book;
    std::string error;
    const auto details=shelfDetails();
    std::string file=bookPath_.substr(bookPath_.find_last_of('/')+1);
    file=file.substr(0,file.find_last_of('.'));
    std::vector<books::KavitaAnnotation> remote;
    if(!kavita.findBook({details.title,file,details.author},hash,book,error) ||
       !kavita.annotations(book,remote,error)) {
      typographyNotice_=error.empty()?"Sync stopped":error;
      return false;
    }
    auto local=books::loadHighlights(bookPath_);
    const auto ledger=books::loadKavitaLedger(bookPath_);
    const auto known=[&](int id) {
      return std::any_of(ledger.begin(),ledger.end(),[&](const auto& e){return e.id==id;});
    };
    ZipFile zip(packagePath_);
    const int spines=upstreamEpub_->getSpineItemsCount();
    std::set<int> chapters;
    for(const auto& h:local)chapters.insert(static_cast<int>(h.spine));
    for(const auto& a:remote)chapters.insert(a.page);
    size_t sent=0,received=0,skipped=0;
    std::vector<books::SyncedHighlight> learned;
    std::vector<books::ClipText> clips;
    auto merged=local;
    for(const int spine:chapters) {
      if(interrupted || !error.empty())break;
      const auto here=[&](const auto& h){return static_cast<int>(h.spine)==spine;};
      const auto waiting=std::count_if(local.begin(),local.end(),here)+
          std::count_if(remote.begin(),remote.end(),[&](const auto& a){return a.page==spine;});
      books::ChapterText text;  // one chapter in memory at a time
      if(spine>=spines || !readChapterText(zip,spine,text)) {skipped+=static_cast<size_t>(waiting);continue;}
      std::vector<books::Highlight> there;
      for(const auto& a:remote) {
        if(a.page!=spine)continue;
        const auto range=text.find(a.text,a.startPath);
        const books::Highlight h{static_cast<uint32_t>(spine),range.begin,range.end};
        if(!books::validHighlight(h)) {if(!known(a.id))++skipped;continue;}
        there.push_back(h);
        if(known(a.id))continue;
        const bool have=std::any_of(merged.begin(),merged.end(),[&](const auto& l){return books::coversHighlight(l,h);});
        if(!have) {
          if(!books::mergeHighlight(merged,h)) {++skipped;continue;}
          clips.push_back({h.spine,h.begin,h.end,a.text});
          ++received;
        }
        learned.push_back({a.id,h});
      }
      for(const auto& h:local) {
        if(!here(h) || interrupted)continue;
        if(std::any_of(there.begin(),there.end(),[&](const auto& t){return books::coversHighlight(t,h);}) ||
           std::any_of(ledger.begin(),ledger.end(),[&](const auto& e){return books::coversHighlight(e.range,h);}))continue;
        books::ChapterText::Passage passage;
        if(!text.passage({h.begin,h.end},passage)) {++skipped;continue;}
        int id=0;
        if(!kavita.create(book,spine,passage,id,error))break;
        ++sent;
        // At once: a sync cut off here must not send it again.
        (void)books::appendKavitaLedger(bookPath_,{{id,h}});
      }
    }
    // The highlights first: a ledger naming one not saved would hide it.
    bool saved=true;
    if(received) {
      saved=books::saveHighlights(bookPath_,merged);
      if(saved)for(const auto& clip:clips)(void)books::rememberClipText(bookPath_,clip);
      highlightsLoaded_=false;
    }
    if(saved)(void)books::appendKavitaLedger(bookPath_,learned);
    if(!saved)typographyNotice_="Cannot save highlights";
    else if(!error.empty())typographyNotice_=error;
    else if(interrupted)typographyNotice_="Sync stopped";
    else if(!sent && !received && !skipped)typographyNotice_="Highlights are in step";
    else typographyNotice_="Sent "+std::to_string(sent)+", received "+std::to_string(received)+
        (skipped?", skipped "+std::to_string(skipped):"");
    return saved && error.empty() && !interrupted;
  }
  // A pop-up over the page: |lines| of text, then |rows|, the |chosen| one
  // marked. Text the UI faces lack is in the fallback font.
  void showPopup(const std::string& title,const std::vector<std::string>& lines,
                 const std::vector<std::string>& rows={},int chosen=-1,int width=281) {
    using books::PopupBox;
    constexpr int step=22;
    popup_=books::popupBox(static_cast<int>(rows.size()),
        lines.empty()?0:static_cast<int>(lines.size())*step+6,width);
    const auto& box=popup_;
    const auto style=books::uiTheme().style;
    const bool modern=style==books::UiTheme::Style::Modern,minimal=style==books::UiTheme::Style::Minimal;
    const bool classic=style==books::UiTheme::Style::Classic;
    auto& ui=books::UiText::instance();
    int left=minimal?92:16,px=classic?23:18;  // beside Minimal's dot, further left when a row is long
    const auto longest=[&] {
      int w=0;
      for(const auto& row:rows)w=std::max(w,minimal?ui.width(books::utf8Upper(row),px,2):ui.width(row,px));
      return w;
    };
    if(minimal && longest()>box.w-left-12)left=40;
    while(px>15 && longest()>box.w-left-12)--px;
    books::paintPopup(display_,box,chosen,left-16);
    const auto text=[&](const std::string& value,int x,int y,int w,bool centred,int size) {
      if(!books::drawPopupText(display_,value,x,y,w,centred,size))
        renderer_.drawText(2,x,y+(PopupBox::kRow-renderer_.getLineHeight(2))/2,
            renderer_.truncatedText(2,value.c_str(),w).c_str());
    };
    text(title,box.x+12,box.y+(classic?0:4),box.w-24,true,classic?21:20);
    const int linePx=books::uiMetrics().detailPx;
    auto& small=books::uiFace(linePx);
    int y=box.y+PopupBox::kRow+6;
    for(const auto& line:lines) {
      if(small.available() && small.drawable(line))
        small.draw(display_,box.x+16,y,small.fit(line,linePx,box.w-32),linePx,box.x+box.w-16);
      else renderer_.drawText(2,box.x+16,y-3,renderer_.truncatedText(2,line.c_str(),box.w-32).c_str());
      y+=step;
    }
    for(int i=0;i<box.rows;++i) {
      text(rows[i],modern?box.x+16:box.x+left,box.rowY(i),modern?box.w-32:box.w-left-12,modern,px);
      if(i==chosen && !books::uiThemed())books::xorRect(display_,box.x+6,box.rowY(i),box.w-12,PopupBox::kRow);
    }
    display_.displayBuffer();
  }
  // |text| in lines for a pop-up of |width|.
  std::vector<std::string> popupLines(const std::string& text,int width) {
    const int px=books::uiMetrics().detailPx;
    auto& ui=books::uiFace(px);
    if(ui.available() && ui.drawable(text))return ui.wrap(text,px,width-32);
    return renderer_.wrappedText(2,text.c_str(),width-32,200);
  }
  // The pop-up's row tapped, or -1.
  int popupRowAt(int x,int y) const {return popup_.rowAt(x,y);}
  // The choice: the two positions, then what to do. |choice| 0 cancels, 1
  // takes the server's position, 2 keeps (and uploads) this Q2's.
  void showSyncConflict(int choice) {
    const auto& c=syncConflict_;
    const int server=static_cast<int>(c.remote.percentage*100.f+0.5f);
    const int here=static_cast<int>(c.local*100.f+0.5f);
    const auto percent=[](const char* label,int value) {return books::tr(label)+std::to_string(value)+"%";};
    auto there=percent("Server: ",server);
    if(!c.remote.device.empty())there+=" ("+clippedLabel(c.remote.device,18)+")";
    const bool ahead=c.kind==books::SyncConflict::ServerAhead;
    render();
    showPopup(books::trTitle("Reading positions differ"),
        {percent("This Q2: ",here),there,
         books::tr(ahead?"Another device read further.":"The server's position is older.")},
        {books::tr("Cancel"),percent("Go to the server's ",server),
         percent(ahead?"Upload this Q2's ":"Keep and upload ",here)},choice);
  }
  void dumpToc() {
    if(!upstreamEpub_)return;
    const int count=upstreamEpub_->getTocItemsCount();
    std::printf("Books TOC entries: %d\n",count);
    for(int i=0;i<count;++i) {
      const auto t=upstreamEpub_->getTocItem(i);
      std::printf("toc=%d spine=%d depth=%u title=%s anchor=%s\n",
          i,t.spineIndex,t.level,t.title.c_str(),t.anchor.c_str());
    }
  }
  // The original CrossPoint Page already serializes clickable link boxes
  // and EPUB footnote references. These APIs only adapt Q2 input to them.
  std::vector<std::string> pageLinks() {
    std::vector<std::string> hrefs;
    if(!upstreamSection_)return hrefs;
    auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
    if(!page)return hrefs;
    for(const auto& link:page->links) {
      if(!link.href[0])continue;
      const std::string href=link.href;
      if(std::find(hrefs.begin(),hrefs.end(),href)==hrefs.end())
        hrefs.push_back(href);
    }
    for(const auto& note:page->footnotes) {
      if(!note.href[0])continue;
      const std::string href=note.href;
      if(std::find(hrefs.begin(),hrefs.end(),href)==hrefs.end())
        hrefs.push_back(href);
    }
    return hrefs;
  }
  std::vector<books::Bookmark> jumpHistory_;
  bool followLink(const std::string& href) {
    if(currentSpine_<0 || !upstreamSection_ || !upstreamEpub_)return false;
    const auto current=metadata().getSpineEntry(currentSpine_).href;
    const auto destination=books::resolveInternalLink(current,href);
    if(!destination.valid)return false;
    int target=-1;
    for(int i=0;i<metadata().getSpineCount();++i) {
      if(metadata().getSpineEntry(i).href==destination.path) {
        target=i;break;
      }
    }
    if(target<0)return false;
    if(jumpHistory_.size()>=16)jumpHistory_.erase(jumpHistory_.begin());
    const auto original=books::Bookmark{
        currentSpine_,currentPage_,upstreamSection_->getVisibleTextOffsetForPage(
          static_cast<uint16_t>(currentPage_)).value_or(0)};
    if(target!=currentSpine_ && !loadSpine(target,1))return false;
    if(!destination.anchor.empty()) {
      if(!upstreamSection_)return false;
      auto page=upstreamSection_->findAnchor(destination.anchor);
      // Don't stall reading for unbounded chapters or unresolved links.
      for(int steps=0;!page && upstreamSection_->isBuilding() && steps<128;++steps) {
        if(!upstreamSection_->buildSomeMore(2))break;
        page=upstreamSection_->findAnchor(destination.anchor);
      }
      if(!page)return false;
      currentPage_=*page;
    } else currentPage_=0;
    jumpHistory_.push_back(original);
    clearRasterCache();
    persistPosition();
    return true;
  }
  bool goBackFromLink() {
    if(jumpHistory_.empty())return false;
    const auto mark=jumpHistory_.back();
    if(!goToBookmark(mark))return false;
    jumpHistory_.pop_back();
    clearRasterCache();
    return true;
  }
  bool hasLinkHistory() const {return !jumpHistory_.empty();}
  bool isFootnoteLink(const std::string& href) {
    if(!upstreamSection_)return false;
    auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
    if(!page)return false;
    for(const auto& note:page->footnotes)
      if(href==note.href)
        return !footnotePreview(href).empty();
    return false;
  }
  std::string touchedLink(int touchX,int touchY) {
    if(!upstreamSection_ || touchY<TOP || touchY>=BOTTOM)return {};
    auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
    if(!page)return {};
    for(const auto& link:page->links)
      if(link.href[0] &&
         link.contains(touchX-preferences_.margin,touchY-TOP,5,20))
        return link.href;
    return {};
  }
  std::string footnotePreview(const std::string& href) {
    if(currentSpine_<0)return {};
    return books::loadFootnotePreview(archive_,
      metadata().getSpineEntry(currentSpine_).href,href);
  }
  void showFootnotePopup(const std::string& href) {
    std::string note=footnotePreview(href);
    if(note.empty())note=books::tr("Preview unavailable.");
    render();
    auto lines=popupLines(note,kTextPopup);
    if(lines.size()>9)lines.resize(9);
    showPopup(books::tr("Footnote"),lines,{},-1,kTextPopup);
  }
  bool followTouchedLink(int touchX,int touchY) {
    if(!upstreamSection_ || touchY<TOP || touchY>=BOTTOM)return false;
    auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
    if(!page)return false;
    for(const auto& link:page->links) {
      if(!link.href[0])continue;
      if(link.contains(touchX-preferences_.margin,touchY-TOP,5,20))
        return followLink(link.href);
    }
    return false;
  }
  void showLinksMenu(int selected) {
    using L=books::MenuLayout;
    paintListBar("Links and footnotes");
    const auto links=pageLinks();
    const int count=static_cast<int>(links.size()),first=L::first(selected,count);
    if(links.empty())drawMenuText(L::textX(),L::textTop(L::rowY(0),16),"No links on this page");
    for(int row=0;row<L::rows() && first+row<count;++row) {
      const int index=first+row,y=L::rowY(row);
      const auto label=std::to_string(index+1)+". "+links[index];
      drawMenuText(L::textX(),L::textTop(y,16),fitMenuText(label,L::valueRight()-L::textX()).c_str());
      if(index==selected)invertMenuRect(0,y,L::kWidth,L::rowH());
    }
    books::paintScroll(display_,first,L::rows(),count,L::barH());
    display_.displayBuffer();
  }
  const std::vector<books::Highlight>& highlights() {
    if(!highlightsLoaded_) {
      highlights_=books::loadHighlights(bookPath_);
      highlightsLoaded_=true;
    }
    return highlights_;
  }
  size_t searchMatchCount() const {return searchMatches_.size();}
#ifndef BOOKS_Q2_RUNTIME
  bool publisherFontActive() const {
#ifdef BOOKS_HAVE_FREETYPE
    return upstreamFontId_==publisherFontBase+fontIdForTypography(typography_);
#else
    return false;
#endif
  }
#endif
  bool searchOpen() const {return searchMode_!=SearchMode::None;}
  bool searchRunning() const {return searchRunning_;}
  bool searchPreview() const {return searchOrigin_.has_value();}
  // The matches' rows: from here down, five of this height.
  static int resultsTop() {return books::uiThemed()?62:78;}
  static int resultH() {return books::uiThemed()?40:36;}
  void showBookSearch() {
    using L=books::MenuLayout;
    constexpr int keyX=14,keyY=105,keyW=86,keyH=39;
    paintListBar("Find in book");
    if(searchMode_==SearchMode::Query) {
      drawField(14,57,347,29);
      if(!drawUiText(22,63,fitMenuText(bookQuery_,330),2,354))
        renderer_.drawText(2,20,54,renderer_.truncatedText(2,bookQuery_.c_str(),333).c_str());
      for(int key=0;key<books::kT9Keys;++key) {
        const int x=keyX+(key%4)*keyW,y=keyY+(key/4)*keyH;
        const auto name=bookKeypad_.label(key);
        if(books::drawKey(display_,x,y,keyW-2,keyH-2,books::tr(name),key==bookKey_))continue;
        drawField(x,y,keyW-2,keyH-2);
        drawMenuText(x+7,y+9,name.c_str(),2,x+keyW-2);
        if(key==bookKey_)books::paintKey(display_,x,y,keyW-2,keyH-2,true);
      }
    } else {
      const auto count=std::to_string(searchMatches_.size())+
          (searchLimit_?"+ ":" ")+books::tr("Matches");
      const int head=books::uiThemed()?42:53;
      if(books::uiThemed())drawDetailText(L::textX(),head,count.c_str(),200);
      else drawMenuText(L::textX(),head,count.c_str(),2);
      if(searchRunning_)drawDetailText(203,head,"Searching...",356);
      else if(searchFailedSpines_)drawDetailText(203,head,"Some chapters skipped",356);
      if(searchMatches_.empty() && !searchRunning_)drawMenuText(20,117,"No matches",2);
      constexpr size_t rows=5;
      const size_t last=searchMatches_.empty()?0:searchMatches_.size()-1;
      const size_t first=(std::min(searchSelection_,last)/rows)*rows;
      for(size_t row=0;row<rows && first+row<searchMatches_.size();++row) {
        const auto& item=searchMatches_[first+row];
        const int y=resultsTop()+static_cast<int>(row)*resultH();
        const auto title=std::string(books::tr("Chapter"))+" "+std::to_string(item.spine+1);
        const int x=books::uiThemed()?L::textX():20;
        drawDetailText(x,y+(books::uiThemed()?2:0),title.c_str(),355);
        auto& ui=books::UiText::instance();
        const int px=books::uiMetrics().barPx;
        books::paintSecond(display_,0,y-2,375,17);
        if(!ui.available() || !drawUiText(x,y+16,ui.fit(item.snippet,px,352-x),2,354,px))
          renderer_.drawText(2,20,y+7,renderer_.truncatedText(2,item.snippet.c_str(),333).c_str());
        if(first+row==searchSelection_) {
          invertMenuRect(13,y-2,349,resultH()-2);
          books::paintPickQuiet(display_,x,y,355-x,15);
        }
      }
      drawMenuText(books::uiThemed()?28:L::textX(),277,books::trTitle("New search").c_str(),2,175);
      if(searchLimit_)drawMenuText(199,277,books::trTitle("More results").c_str(),2,350);
      if(!searchRunning_ && searchSelection_>=searchMatches_.size()) {
        const bool more=searchSelection_>searchMatches_.size();
        books::paintKey(display_,more?184:13,266,172,32,true);
      }
    }
    display_.displayBuffer();
  }
  // A field, or a key before its selection.
  void drawField(int x,int y,int w,int h) {
    if(books::uiThemed())books::paintKey(display_,x,y,w,h,false,8);
    else renderer_.drawRect(x,y,w,h,true);
  }
  bool startBookSearch(std::string query) {
    auto normalized=books::bookSearchQuery(query);
    if(normalized.empty() || !upstreamEpub_)return false;
    // TXT books already use a cached EPUB package; search that same
    // spine so offsets match the reader. No duplicate archive-wide index.
    searchArchive_=std::make_unique<ZipFile>(packagePath_);
    searchPaint_={};
    searchFailedSpines_=0;
    bookQuery_=std::move(query);
    searchQuery_=std::move(normalized);
    searchPrefix_=books::BookSearchChapter::prefixTable(searchQuery_);
    searchMatches_.clear();
    searchSelection_=0;
    searchSpine_=0;
    searchStartOffset_=0;
    searchLimit_=false;
    searchRunning_=true;
    searchMode_=SearchMode::Results;
    return true;
  }
  void enterBookSearch(bool newQuery=false) {
    searchMode_=!newQuery && (searchRunning_ || !searchMatches_.empty())?
        SearchMode::Results:SearchMode::Query;
    if(searchMode_==SearchMode::Query){bookKeypad_.reset();bookKey_=books::T9Keypad::Abc;}
    showBookSearch();
  }
  void searchTick(const books::Q2SocketInput* input=nullptr) {
    if(!searchRunning_)return;
    constexpr size_t limit=256;
    const int count=upstreamEpub_?upstreamEpub_->getSpineItemsCount():0;
    if(searchSpine_<count && searchArchive_) {
      const auto item=upstreamEpub_->getSpineItem(searchSpine_);
      auto& zip=*searchArchive_;
      size_t bytes=0;
      bool good=false;
      if(zip.getInflatedFileSize(item.href.c_str(),&bytes) && bytes && bytes<=MAX_SEARCH_XML_BYTES) {
        std::unique_ptr<XML_ParserStruct,decltype(&XML_ParserFree)> parser(XML_ParserCreate(nullptr),&XML_ParserFree);
        if(parser) {
          const size_t prior=searchMatches_.size();
          books::BookSearchChapter scanner(searchQuery_,searchPrefix_,searchSpine_,searchMatches_,limit,searchStartOffset_);
          scanner.attach(parser.get());
          ChapterXmlSink sink(parser.get(),MAX_SEARCH_XML_BYTES,input);
          good=zip.readFileToStream(item.href.c_str(),sink,4096,true) && sink.finish();
          if(!good)searchMatches_.erase(searchMatches_.begin()+prior,searchMatches_.end());
          if(sink.yielded())return;
        }
      }
      if(!good)++searchFailedSpines_;
      if(searchMatches_.size()>=limit)searchStartOffset_=searchMatches_.back().begin+1;
      else {++searchSpine_;searchStartOffset_=0;}
    }
    searchLimit_=searchMatches_.size()>=limit;
    searchRunning_=searchSpine_<count && !searchLimit_;
    if(!searchRunning_)searchArchive_.reset();
    const auto now=ReaderClock::now();
    if(!searchRunning_ || now-searchPaint_>=std::chrono::milliseconds(150)) {
      searchPaint_=now;
      showBookSearch();
    }
  }
  bool restoreSearchOrigin() {
    if(!searchOrigin_)return false;
    const auto origin=*searchOrigin_;
    if(currentSpine_!=origin.spine && (!loadSpine(origin.spine,1) || currentSpine_!=origin.spine))return false;
    placeSavedPosition(origin);
    searchOrigin_.reset();
    searchHighlight_.reset();
    return true;
  }
  bool goToSearchMatch(size_t index) {
    if(index>=searchMatches_.size())return false;
    const auto& match=searchMatches_[index];
    const auto before=currentPosition();
    const bool firstPreview=!searchOrigin_;
    if(firstPreview) {
      flushPosition();
      searchOrigin_=before;
    }
    if((currentSpine_!=match.spine && !loadSpine(match.spine,1)) ||
       currentSpine_!=match.spine || !upstreamSection_) {
      if(currentSpine_!=before.spine)(void)loadSpine(before.spine,1);
      if(currentSpine_==before.spine)placeSavedPosition(before);
      if(firstPreview)searchOrigin_.reset();
      return false;
    }
    books::ReadingPosition target{match.spine,0};
    target.engine='o';
    target.textOffset=match.begin;
    placeSavedPosition(target);
    if(!upstreamSection_ || interrupted) {
      if(firstPreview)searchOrigin_.reset();
      return false;
    }
    searchHighlight_=match;
    searchSelection_=index;
    return true;
  }
  bool loadMoreSearchMatches() {
    if(!searchLimit_)return false;
    if(!searchArchive_) {
      searchArchive_=std::make_unique<ZipFile>(packagePath_);
    }
    searchMatches_.clear();
    searchSelection_=0;
    searchLimit_=false;
    searchRunning_=true;
    showBookSearch();
    return true;
  }
  enum class SearchInput { Stay, Close, Book };
  SearchInput bookSearchInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    const bool touch=event.kind==K::TouchUp;
    if(action==A::Back || (touch && event.y<45)) {
      searchRunning_=false;searchArchive_.reset();searchMode_=SearchMode::None;
      return SearchInput::Close;
    }
    if(searchMode_==SearchMode::Query) {
      if(action==A::Next || action==A::Previous)
        bookKey_=(bookKey_+(action==A::Next?1:books::kT9Keys-1))%books::kT9Keys;
      bool activate=action==A::Confirm;
      if(touch && event.x>=14 && event.x<358 && event.y>=105 && event.y<261) {
        bookKey_=(event.y-105)/39*4+(event.x-14)/86;activate=true;
      }
      if(activate && bookKeypad_.press(bookKey_,bookQuery_,96)==books::T9Result::Done)
        (void)startBookSearch(bookQuery_);
    } else {
      if(touch && event.y>=269) {
        if(event.x>=184 && loadMoreSearchMatches())return SearchInput::Stay;
        searchRunning_=false;searchArchive_.reset();
        searchLimit_=false;searchMatches_.clear();
        enterBookSearch(true);
        return SearchInput::Stay;
      }
      const size_t rows=searchMatches_.size()+static_cast<size_t>(!searchRunning_)+static_cast<size_t>(searchLimit_);
      if(action==A::Next && searchSelection_+1<rows)++searchSelection_;
      if(action==A::Previous && searchSelection_)--searchSelection_;
      bool activate=action==A::Confirm;
      if(touch && event.y>=resultsTop() && event.y<resultsTop()+5*resultH()) {
        const size_t last=searchMatches_.empty()?0:searchMatches_.size()-1;
        const size_t index=(std::min(searchSelection_,last)/5)*5+(event.y-resultsTop())/resultH();
        if(index<searchMatches_.size()){searchSelection_=index;activate=true;}
      }
      if(activate && searchSelection_>searchMatches_.size() && loadMoreSearchMatches())return SearchInput::Stay;
      if(activate && !searchRunning_ && searchSelection_==searchMatches_.size()) {
        searchArchive_.reset();searchLimit_=false;searchMatches_.clear();
        enterBookSearch(true);
        return SearchInput::Stay;
      }
      if(activate && goToSearchMatch(searchSelection_)) {
        searchMode_=SearchMode::None;
        return SearchInput::Book;
      }
    }
    if(action!=A::None && event.kind!=K::TouchMove && event.kind!=K::TouchDown)showBookSearch();
    return SearchInput::Stay;
  }
  void stepBookSearch(int direction) {
    if(direction>0 && searchSelection_+1<searchMatches_.size())(void)goToSearchMatch(searchSelection_+1);
    if(direction<0 && searchSelection_) (void)goToSearchMatch(searchSelection_-1);
  }
  bool handleSearchPreview(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    if(!searchPreview())return false;
    if(event.kind==K::KeyDown && event.value==218 && searchHold_==ReaderClock::time_point{})
      searchHold_=ReaderClock::now();
    const bool hold=action==A::Confirm && searchHold_!=ReaderClock::time_point{} &&
        ReaderClock::now()-searchHold_>=std::chrono::milliseconds(550);
    if(event.kind==K::KeyUp)searchHold_={};
    if(action==A::Back) {(void)restoreSearchOrigin();present();}
    else if(hold || (event.kind==K::TouchUp && event.y>=(books::uiThemed()?kHintY:272))) {
      searchOrigin_.reset();
      searchHighlight_.reset();
      persistPosition();
      present();
    } else if(action==A::Confirm)enterBookSearch();
    else if(action==A::Next || action==A::Previous) {
      stepBookSearch(action==A::Next?1:-1);present();
    }
    return true;
  }
  bool beginTextSelection() {
    if(!upstreamSection_)return false;
    auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
    if(!page)return false;
    selectedWords_=books::selectableWords(
        *page,renderer_,upstreamFontId_,preferences_.margin,TOP);
    selectionAnchor_=selectedWords_.empty()?-1:0;
    selectionFocus_=selectionAnchor_;
    return selectionAnchor_>=0;
  }
  bool selectTouchWord(int x,int y,bool extend) {
    if(!extend || selectedWords_.empty())
      if(!beginTextSelection())return false;
    const int picked=books::hitSelectableWord(selectedWords_,x,y);
    if(picked<0)return false;
    if(!extend)selectionAnchor_=picked;
    selectionFocus_=picked;
    return true;
  }
  bool stepSelection(int direction,bool extend=false) {
    if(selectedWords_.empty() && !beginTextSelection())return false;
    selectionFocus_=std::clamp(selectionFocus_+direction,0,
                              static_cast<int>(selectedWords_.size())-1);
    if(!extend)selectionAnchor_=selectionFocus_;
    return true;
  }
  void discardSelection() {
    selectedWords_.clear();
    selectionAnchor_=-1;selectionFocus_=-1;
  }
  bool selectionRange(uint32_t& begin,uint32_t& end) const {
    if(selectionAnchor_<0||selectionFocus_<0 ||
       selectionAnchor_>=static_cast<int>(selectedWords_.size()) ||
       selectionFocus_>=static_cast<int>(selectedWords_.size()))return false;
    begin=UINT32_MAX;end=0;
    const int lo=std::min(selectionAnchor_,selectionFocus_);
    const int hi=std::max(selectionAnchor_,selectionFocus_);
    for(int i=lo;i<=hi;++i) {
      begin=std::min(begin,selectedWords_[i].begin);
      end=std::max(end,selectedWords_[i].end);
    }
    return begin<end;
  }
  std::string selectedText() const {
    if(selectionAnchor_<0||selectionFocus_<0)return {};
    const int lo=std::min(selectionAnchor_,selectionFocus_);
    const int hi=std::max(selectionAnchor_,selectionFocus_);
    std::string text;
    for(int i=lo;i<=hi && text.size()<400;++i) {
      if(!text.empty())text+=' ';
      text+=selectedWords_[i].text;
    }
    return text.substr(0,400);
  }
  std::string selectedSearchText() const {
    if(selectionAnchor_<0 || selectionFocus_<0)return {};
    const int first=std::min(selectionAnchor_,selectionFocus_);
    const int last=std::max(selectionAnchor_,selectionFocus_);
    std::vector<const books::SelectedWord*> words;
    for(int i=first;i<=last;++i)words.push_back(&selectedWords_[i]);
    std::sort(words.begin(),words.end(),[](const auto* a,const auto* b) {
      return a->begin==b->begin?a->end<b->end:a->begin<b->begin;
    });
    std::string text;
    uint32_t end=0;
    for(const auto* item:words) {
      if(item->end<=end)continue;
      if(!text.empty() && item->begin>end)text+=' ';
      const std::string& word=item->text;
      size_t count=0;
      for(size_t pos=0;pos<word.size();++count)(void)books::utf8case::next(word,pos);
      // A rendered discretionary hyphen has no source offset. The next
      // token can be adjacent, as it is for CJK text and inline styling.
      const bool discretionary=!word.empty() && word.back()=='-' && count>item->end-item->begin;
      text.append(word,0,word.size()-static_cast<size_t>(discretionary));
      if(text.size()>384)return {};
      end=item->end;
    }
    return text;
  }
  bool saveSelectionHighlight() {
    uint32_t start=0,end=0;
    if(!selectionRange(start,end) ||
       !books::addHighlight(bookPath_,{
         static_cast<uint32_t>(currentSpine_),start,end}))return false;
    // Keep the words for a clippings export (offsets alone can't be read back).
    (void)books::rememberClipText(bookPath_,{static_cast<uint32_t>(currentSpine_),start,end,selectedText()});
    highlightsLoaded_=false;
    return true;
  }
  bool eraseSelectionHighlight() {
    uint32_t start=0,end=0;
    if(!selectionRange(start,end) ||
       !books::removeHighlightAt(bookPath_,
         static_cast<uint32_t>(currentSpine_),start))return false;
    highlightsLoaded_=false;
    return true;
  }
  void paintHighlightOverlay() {
    if(!upstreamSection_ || currentSpine_<0)return;
    const auto& highlights=this->highlights();
    const bool found=searchHighlight_ && searchHighlight_->spine==currentSpine_;
    if(highlights.empty() && selectionAnchor_<0 && !found)return;
    auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
    if(!page)return;
    const auto words=books::selectableWords(
        *page,renderer_,upstreamFontId_,preferences_.margin,TOP);
    uint32_t start=0,end=0;
    const bool active=selectionRange(start,end);
    for(const auto& word:words) {
      bool marked=(active && books::overlapsVisibleWord(word,start,end)) ||
          (found && books::overlapsVisibleWord(word,searchHighlight_->begin,searchHighlight_->end));
      if(!marked)
        for(const auto& h:highlights)
          if(h.spine==static_cast<uint32_t>(currentSpine_) &&
             books::overlapsVisibleWord(word,h.begin,h.end)) {
            marked=true;break;
          }
      if(marked)books::paintHighlight(display_,word.x-1,word.y+2,word.width+2,
                              std::max(8,word.height-7));
    }
  }
  void showSelectionPreview(bool extending=false) {
    render();
    const auto hint=books::trTitle(extending?"Selecting text":"Choose a word");
    if(books::uiThemed())books::paintToast(display_,hint,kHintY);
    else {
      renderer_.fillRect(10,254,355,47,true);
      display_.clearRect(12,256,351,43);
      drawMenuText(20,265,hint.c_str());
    }
    display_.displayBuffer();
  }
  void showTextSelectionMenu(int option) {
    render();
    std::vector<std::string> rows;
    for(const char* row:{"Highlight","Define","Remove","Find","Cancel"})rows.push_back(books::tr(row));
    showPopup(clippedLabel(selectedText(),44),{},rows,option);
  }
  // DI-03: every match from every dictionary, paged with the wheel. Pages
  // are laid out once per lookup; the overlay shows one at a time.
  void showDictionaryDefinition(int step=0) {
    const auto selected=selectedText();
    if(step==0 || selected!=dictionaryWord_) {
      dictionaryWord_=selected;
      dictionaryPages_.clear();
      dictionaryPage_=0;
      const auto matches=books::lookupDefinitions(selected);
      if(!matches.empty())  // DI-04: the words looked up, for review later
        (void)books::logVocabulary(selected,matches.front().headword,metadata().coreMetadata.title);
      constexpr int kLines=7;
      for(size_t m=0;m<matches.size();++m) {
        const std::string header=matches[m].headword+" · "+matches[m].source;
        auto lines=popupLines(matches[m].text,kTextPopup);
        if(lines.size()>200)lines.resize(200);
        for(size_t l=0;l<lines.size() || l==0;l+=kLines) {
          DictionaryPage page{header,{}};
          for(size_t k=l;k<std::min(lines.size(),l+kLines);++k)page.lines.push_back(lines[k]);
          dictionaryPages_.push_back(std::move(page));
          if(lines.empty())break;
        }
      }
    } else {
      dictionaryPage_=std::clamp(dictionaryPage_+step,0,
          std::max(0,static_cast<int>(dictionaryPages_.size())-1));
    }
    render();
    if(dictionaryPages_.empty())
      return showPopup(clippedLabel(selected,32),{books::tr("No match in the dictionaries")},{},-1,kTextPopup);
    const auto& page=dictionaryPages_[dictionaryPage_];
    showPopup(page.header,page.lines,{},-1,kTextPopup);
  }
  bool hasMoreDictionaryPages() const {return dictionaryPages_.size()>1;}
  bool rememberPage() {
    const uint32_t offset=upstreamSection_?
      upstreamSection_->getVisibleTextOffsetForPage(
        static_cast<uint16_t>(currentPage_)).value_or(0):0;
    const bool saved=books::addBookmark(bookPath_,
      {currentSpine_,currentPage_,offset});
    typographyNotice_=saved?"Bookmark saved":"Cannot save bookmark";
    return saved;
  }
  std::vector<books::Bookmark> bookmarks() const {
    return books::loadBookmarks(bookPath_);
  }
  bool goToBookmark(const books::Bookmark& mark) {
    // Bookmark chapter numbers are OPF spine indices, not TOC entry ordinals.
    if(mark.spine<0 || !loadSpine(mark.spine,1))return false;
    if(upstreamSection_ && mark.textOffset) {
      while(upstreamSection_->isBuilding() &&
           !upstreamSection_->buildReachedVisibleTextOffset(mark.textOffset)) {
        if(!upstreamSection_->buildSomeMore(2))break;
      }
      currentPage_=upstreamSection_->getPageForVisibleTextOffset(
        mark.textOffset).value_or(static_cast<uint16_t>(
          std::min(mark.page,pageCount()-1)));
    } else currentPage_=std::min(mark.page,pageCount()-1);
    persistPosition();
    return true;
  }
  // Chapter/bookmark list: Q2 Pod's list layout (MenuLayout). The names use
  // the reading font, so chapters in any script show.
  int navCount(bool showingBookmarks) const {
    return static_cast<int>(showingBookmarks?bookmarks().size():chapterCount());
  }
  // The item tapped at y, or -1 off the rows.
  int navRowAt(bool showingBookmarks,int selected,int y) const {
    const int count=navCount(showingBookmarks);
    return books::MenuLayout::itemAt(books::MenuLayout::first(selected,count),count,y);
  }
  void showNavigationMenu(bool showingBookmarks,int selected) {
    using L=books::MenuLayout;
    paintListBar(showingBookmarks?"Bookmarks":"Chapters");
    const auto marks=showingBookmarks?bookmarks():
      std::vector<books::Bookmark>{};
    const size_t count=showingBookmarks?marks.size():chapterCount();
    if(!count)drawMenuText(L::textX(),L::textTop(L::rowY(0),16),showingBookmarks?"No bookmarks yet":"No chapters");
    const int height=renderer_.getLineHeight(1);
    const int start=L::first(selected,static_cast<int>(count));
    for(int row=0;row<L::rows() && start+row<static_cast<int>(count);++row) {
      const int item=start+row;
      const int y=L::rowY(row);
      std::string label;
      if(showingBookmarks) {
        const auto& mark=marks[item];
        label="Ch "+std::to_string(mark.spine+1)+
          " - Page "+std::to_string(mark.page+1);
      } else label=std::to_string(item+1)+". "+chapterName(item);
      const int room=L::valueRight()-L::textX();
      if(!books::uiThemed() ||
         !drawUiText(L::textX(),L::textTop(y,16),fitMenuText(label,room),2,L::valueRight()))
        renderer_.drawText(1,L::textX(),L::textTop(y,height),
            renderer_.truncatedText(1,label.c_str(),room).c_str());
      if(item==selected)invertMenuRect(0,y,L::kWidth,L::rowH());
    }
    books::paintScroll(display_,start,L::rows(),static_cast<int>(count),L::barH());
    display_.displayBuffer();
  }

  bool adjustPreference(int option) {
    books::ReaderPreferences next=preferences_;
    switch(option) {
      case 2: next.linePercent=next.linePercent==100?120:
          (next.linePercent==120?140:100);break;
      case 3: next.margin=next.margin==14?22:
          (next.margin==22?30:14);break;
      case 4: next.alignment=1-next.alignment;break;
      case 5: next.hyphenation=!next.hyphenation;break;
      case 6: next.embeddedStyle=!next.embeddedStyle;break;
      case 7: books::toggleNight(next,systemDark());break;
      case kPageWarmthItem:
        if(nightShown())return false;
        next.pageWarmth=(next.pageWarmth+1)%books::kPageWarmthCount;
        break;
      case 23: next.bookFonts=!next.bookFonts;break;
      case kSmoothTextItem: next.smoothText=!next.smoothText;break;
      case kTimeLeftItem: next.timeLeft=!next.timeLeft;break;
      case 16: next.focusReading=!next.focusReading;break;
      case 17: {
        const auto& choices=books::autoTurnChoices;
        const auto* at=std::find(std::begin(choices),std::end(choices),next.autoTurnSeconds);
        next.autoTurnSeconds=(at==std::end(choices)||at+1==std::end(choices))?choices[0]:*(at+1);
        break;
      }
      default:return false;
    }
    if(!books::validReaderPreferences(next))return false;
    if(option==17) {
      // A timer, not layout: nothing to re-lay out or invalidate.
      preferences_=next;
      const bool saved=books::saveReaderPreferences(preferences_);
      typographyNotice_=!saved?"Reading settings not saved":
          next.autoTurnSeconds?"Over 2 min idle needs Q2 Pod Smart Awake":"";
      return true;
    }
    if(option==7 || option==kPageWarmthItem || option==kSmoothTextItem || option==kTimeLeftItem) {
      // The raster stores ink coverage. Apply the new palette when presenting.
      // Smooth text is in the raster itself; neither moves any text.
      if(option==kSmoothTextItem)clearRasterCache();
      preferences_=next;
      const bool saved=books::saveReaderPreferences(preferences_);
      typographyNotice_=saved?"":"Reading settings not saved";
      return true;
    }
    const auto previous=preferences_;
    const int spine=currentSpine_;
    const size_t priorPage=currentPage_;
    auto offset=upstreamSection_?
      upstreamSection_->getVisibleTextOffsetForPage(
        static_cast<uint16_t>(currentPage_)):std::nullopt;
    preferences_=next;
    if(option==6 || option==23)selectPublisherFont();
    clearRasterCache();
    if(spine>=0 && (!loadSpine(spine,1)||currentSpine_!=spine)) {
      preferences_=previous;
      if(option==6 || option==23)selectPublisherFont();
      clearRasterCache();
      (void)loadSpine(spine,1);
      currentPage_=std::min(priorPage,pageCount()-1);
      typographyNotice_="Could not update page layout";
      return false;
    }
    // Preserve content position when a completed Section gives an exact
    // visible-text offset; do not assume the old page number is stable after
    // changing margins or line spacing.
    if(upstreamSection_ && offset) {
      while(upstreamSection_->isBuilding() &&
            !upstreamSection_->buildReachedVisibleTextOffset(*offset)) {
        if(!upstreamSection_->buildSomeMore(2))break;
      }
      auto nextPage=upstreamSection_->getPageForVisibleTextOffset(*offset);
      currentPage_=nextPage.value_or(
        static_cast<uint16_t>(std::min(priorPage,pageCount()-1)));
    } else if(pageCount())currentPage_=std::min(priorPage,pageCount()-1);
    if(!books::saveReaderPreferences(preferences_))
      typographyNotice_="Reading settings not saved";
    else typographyNotice_.clear();
    persistPosition();
    return true;
  }
  // Built-in 12pt font ID 2 stays constant when the reader font changes.
  // Scale it for compact menus without loading different SD-card glyph sizes.
  // Crisp fixed 5x7 pixel glyphs; no bilinear resampling or SD font I/O.
  // 2x integer scale makes 10x14 glyphs and fixed 12px character advance.
  // This typography is isolated from the configurable EPUB reading font.
  // Menu text in the reading font's own glyphs, scaled to the bitmap menu
  // font's size: used for translated menus, which need accents the 5x8
  // bitmap font has not. Stops at a whole character before maxX.
  // Menu text sizes in Q2 Pod's px (UiText): a list row's (scale 2), small
  // text (scale 1) and large figures (scale 3).
  static int uiPx(int scale) {
    return scale>=3?38:scale==2?books::uiMetrics().rowPx:books::uiClassic()?16:13;
  }
  // Q2 Pod's TrueType faces, smooth and fixed in size. The capitals sit where
  // the old glyph box did, so callers' coordinates keep working. False when
  // UiText is off or lacks a character (the fallback draws it).
  bool drawUiText(int x,int top,const std::string& text,int scale,int maxX,int px=0) {
    auto& ui=px>0?books::uiFace(px):books::UiText::instance();
    if(!ui.available() || !ui.drawable(text))return false;
    if(px<=0)px=uiPx(scale);
    const int box=scale>=2?16:9,cap=px*7/10;
    ui.draw(display_,x,top+(box+cap)/2-ui.ascent(px),text,px,maxX);
    return true;
  }
  // |text| cut to |width| with an ellipsis, when the UI faces can draw it.
  static std::string fitMenuText(const std::string& text,int width) {
    auto& ui=books::UiText::instance();
    return ui.available() && ui.drawable(text)?ui.fit(text,uiPx(2),width):text;
  }
  // Fallback glyphs: the fixed built-in UI font (slot 2), never the reading
  // font, so changing the book's font or size leaves the menus alone.
  static constexpr int kUiFontSlot=2;
  void drawGlyphMenuText(int x,int top,const std::string& text,int scale,int maxX) {
    const int scale256=scale>=2?180:102;
    const int baseline=top+(scale>=2?13:8);
    const auto* p=reinterpret_cast<const unsigned char*>(text.c_str());
    while(*p) {
      const uint32_t cp=utf8NextCodepoint(&p);
      int32_t advance=0;int topBearing=0;
      const int slot=menuLanguageFont.glyphSlot(kUiFontSlot,cp);
      if(!renderer_.getCodepointMetrics(slot,cp,EpdFontFamily::REGULAR,advance,topBearing))continue;
      if(x+fp4::toPixel(advance*scale256/256)>maxX)break;
      x+=renderer_.drawScaledCodepoint(slot,cp,EpdFontFamily::REGULAR,x,baseline,scale256);
    }
  }
  // The width drawMenuText gives |str| at |scale| (pixel font or glyphs).
  int menuTextWidth(const char* str,int scale) {
    {
      auto& ui=books::UiText::instance();
      const std::string text=books::tr(str);
      if(ui.available() && ui.drawable(text))return ui.width(text,uiPx(scale));
    }
    if(!books::uiTranslated() && !books::uiTheme().active())
      return static_cast<int>(std::strlen(str))*6*scale;
    const std::string text=books::tr(str);
    const int scale256=scale>=2?180:102;
    int width=0;
    const auto* p=reinterpret_cast<const unsigned char*>(text.c_str());
    while(*p) {
      const uint32_t cp=utf8NextCodepoint(&p);
      int32_t advance=0;int topBearing=0;
      if(renderer_.getCodepointMetrics(menuLanguageFont.glyphSlot(kUiFontSlot,cp),cp,
                                       EpdFontFamily::REGULAR,advance,topBearing))
        width+=fp4::toPixel(advance*scale256/256);
    }
    return width;
  }
  // A line of small text on a page.
  void drawDetailText(int x,int top,const char* str,int maxX=352) {
    const int px=books::uiThemed()?books::uiMetrics().detailPx:uiPx(1);
    if(!drawUiText(x,top,books::tr(str),1,maxX,px))drawMenuText(x,top,str,1,maxX);
  }
  void drawMenuText(int x,int top,const char* str,int scale=2,int maxX=352) {
    if(drawUiText(x,top,books::tr(str),scale,maxX))return;
    // Translated menus need accents; Q2 Pod's themes draw smooth text: both
    // use the UI font's glyphs instead of the pixel font.
    if(books::uiTranslated() || books::uiTheme().active()) {
      drawGlyphMenuText(x,top,books::tr(str),scale,maxX);
      return;
    }
    static constexpr uint8_t glyphs[95][5]={
    {0x00,0x00,0x00,0x00,0x00}, // 32
    {0x00,0x00,0x5f,0x00,0x00}, // 33
    {0x00,0x07,0x00,0x07,0x00}, // 34
    {0x12,0x3f,0x12,0x3f,0x12}, // 35
    {0x12,0x15,0x1f,0x05,0x08}, // 36
    {0x13,0x0b,0x04,0x1a,0x19}, // 37
    {0x36,0x49,0x55,0x2a,0x50}, // 38
    {0x00,0x04,0x03,0x00,0x00}, // 39
    {0x00,0x1c,0x22,0x41,0x00}, // 40
    {0x00,0x41,0x22,0x1c,0x00}, // 41
    {0x2a,0x1c,0x3e,0x1c,0x2a}, // 42
    {0x08,0x08,0x3e,0x08,0x08}, // 43
    {0x00,0x40,0x30,0x10,0x00}, // 44
    {0x08,0x08,0x08,0x08,0x08}, // 45
    {0x00,0x60,0x60,0x00,0x00}, // 46
    {0x40,0x30,0x08,0x06,0x01}, // 47
    {0x3e,0x51,0x4d,0x43,0x3e}, // 48
    {0x00,0x42,0x7f,0x40,0x00}, // 49
    {0x42,0x61,0x51,0x49,0x46}, // 50
    {0x41,0x49,0x49,0x49,0x36}, // 51
    {0x18,0x14,0x12,0x7f,0x10}, // 52
    {0x4f,0x49,0x49,0x49,0x31}, // 53
    {0x3e,0x49,0x49,0x49,0x30}, // 54
    {0x01,0x71,0x09,0x05,0x03}, // 55
    {0x36,0x49,0x49,0x49,0x36}, // 56
    {0x06,0x49,0x49,0x49,0x3e}, // 57
    {0x00,0x36,0x36,0x00,0x00}, // 58
    {0x00,0x56,0x36,0x00,0x00}, // 59
    {0x08,0x14,0x22,0x41,0x00}, // 60
    {0x0a,0x0a,0x0a,0x0a,0x0a}, // 61
    {0x00,0x41,0x22,0x14,0x08}, // 62
    {0x02,0x01,0x51,0x09,0x06}, // 63
    {0x3e,0x41,0x5d,0x55,0x5e}, // 64
    {0x7e,0x09,0x09,0x09,0x7e}, // 65
    {0x7f,0x49,0x49,0x49,0x36}, // 66
    {0x3e,0x41,0x41,0x41,0x41}, // 67
    {0x7f,0x41,0x41,0x41,0x3e}, // 68
    {0x7f,0x49,0x49,0x49,0x41}, // 69
    {0x7f,0x09,0x09,0x09,0x01}, // 70
    {0x3e,0x41,0x49,0x49,0x79}, // 71
    {0x7f,0x08,0x08,0x08,0x7f}, // 72
    {0x00,0x41,0x7f,0x41,0x00}, // 73
    {0x30,0x40,0x41,0x3f,0x01}, // 74
    {0x7f,0x08,0x14,0x22,0x41}, // 75
    {0x7f,0x40,0x40,0x40,0x40}, // 76
    {0x7f,0x02,0x0c,0x02,0x7f}, // 77
    {0x7f,0x02,0x04,0x08,0x7f}, // 78
    {0x3e,0x41,0x41,0x41,0x3e}, // 79
    {0x7f,0x09,0x09,0x09,0x06}, // 80
    {0x3e,0x41,0x51,0x21,0x5e}, // 81
    {0x7f,0x09,0x19,0x29,0x46}, // 82
    {0x46,0x49,0x49,0x49,0x31}, // 83
    {0x01,0x01,0x7f,0x01,0x01}, // 84
    {0x3f,0x40,0x40,0x40,0x3f}, // 85
    {0x1f,0x20,0x40,0x20,0x1f}, // 86
    {0x3f,0x40,0x38,0x40,0x3f}, // 87
    {0x63,0x14,0x08,0x14,0x63}, // 88
    {0x03,0x04,0x78,0x04,0x03}, // 89
    {0x61,0x51,0x49,0x45,0x43}, // 90
    {0x00,0x7f,0x41,0x41,0x00}, // 91
    {0x01,0x06,0x08,0x30,0x40}, // 92
    {0x00,0x41,0x41,0x7f,0x00}, // 93
    {0x04,0x02,0x01,0x02,0x04}, // 94
    {0x40,0x40,0x40,0x40,0x40}, // 95
    {0x00,0x01,0x02,0x04,0x00}, // 96
    {0x20,0x54,0x54,0x54,0x78}, // 97
    {0x7f,0x44,0x44,0x44,0x38}, // 98
    {0x38,0x44,0x44,0x44,0x44}, // 99
    {0x38,0x44,0x44,0x44,0x7f}, // 100
    {0x38,0x54,0x54,0x54,0x58}, // 101
    {0x08,0x7e,0x09,0x01,0x02}, // 102
    {0x18,0xa4,0xa4,0xa4,0x7c}, // 103 (descender in row 7)
    {0x7f,0x04,0x04,0x04,0x78}, // 104
    {0x00,0x44,0x7d,0x40,0x00}, // 105
    {0x40,0x80,0x84,0x7d,0x00}, // 106 (descender in row 7)
    {0x7f,0x10,0x28,0x44,0x00}, // 107
    {0x00,0x41,0x7f,0x40,0x00}, // 108
    {0x7c,0x04,0x78,0x04,0x78}, // 109
    {0x7c,0x04,0x04,0x04,0x78}, // 110
    {0x38,0x44,0x44,0x44,0x38}, // 111
    {0xfc,0x24,0x24,0x24,0x18}, // 112 (descender in row 7)
    {0x18,0x24,0x24,0x18,0xfc}, // 113 (descender in row 7)
    {0x7c,0x08,0x04,0x04,0x08}, // 114
    {0x48,0x54,0x54,0x54,0x24}, // 115
    {0x04,0x3f,0x44,0x40,0x20}, // 116
    {0x3c,0x40,0x40,0x20,0x7c}, // 117
    {0x1c,0x20,0x40,0x20,0x1c}, // 118
    {0x3c,0x40,0x30,0x40,0x3c}, // 119
    {0x44,0x28,0x10,0x28,0x44}, // 120
    {0x1c,0xa0,0xa0,0xa0,0x7c}, // 121 (descender in row 7)
    {0x44,0x64,0x54,0x4c,0x44}, // 122
    {0x00,0x08,0x36,0x41,0x00}, // 123
    {0x00,0x00,0x7f,0x00,0x00}, // 124
    {0x00,0x41,0x36,0x08,0x00}, // 125
    {0x04,0x02,0x04,0x04,0x02}, // 126
    };
    for(const unsigned char* p=
          reinterpret_cast<const unsigned char*>(str);*p;++p) {
      const unsigned cp=*p>=32 && *p<=126?*p:static_cast<unsigned>('?');
      if(x+6*scale>maxX)break;
      const uint8_t* glyph=glyphs[cp-32];
      // 8 rows: g j p q y descend into row 7 (in 7 rows "g" read as "9").
      for(int gx=0;gx<5;++gx)
        for(int gy=0;gy<8;++gy)
          if(glyph[gx] & (1u<<gy))
            renderer_.fillRect(x+gx*scale,top+gy*scale,scale,scale,true);
      x+=6*scale;
    }
  }
  // The chosen row of a menu: Q2 Pod's selection when a theme is set,
  // else inverted.
  void invertMenuRect(int x,int y,int w,int h) {books::paintSelection(display_,x,y,w,h);}
  // First visible row of the settings list for a selected row.
  static int menuFirstRow(int selectedRow,int count) {
    return books::MenuLayout::first(selectedRow,count);
  }
  // |items|: the menu items to list, in order (default: all of them). The
  // Books handoff reader lists only the rows it can act on.
  void showTypographyMenu(int selected,const int* items=nullptr,int count=0) {
    // Q2 Pod's list layout (MenuLayout); the page is not rendered under it.
    using L=books::MenuLayout;
    constexpr int kItems=kTypographyItems;
    std::vector<int> rows;
    if(items && count>0)rows.assign(items,items+count);
    else for(int i=0;i<kItems;++i)rows.push_back(i);
    const int listed=static_cast<int>(rows.size());
    const int selectedRow=static_cast<int>(
        std::find(rows.begin(),rows.end(),selected)-rows.begin());
    const int first=menuFirstRow(std::min(selectedRow,listed-1),listed);
    paintListBar("Reading settings");
    const char* labels[]={"Font","Size","Line spacing","Margins","Alignment",
        "Hyphenation","Book CSS","Night mode","Add bookmark","Bookmarks","Chapters",
        "Page links","Return link","Select text","Sync: upload","Sync: download",
        "Focus read","Auto turn","Go to %","About","Dictionaries","Export notes","Find in book","Book fonts","Page warmth",
        "Smooth text","Time left","Sync highlights"};
    const std::string values[]={
      books::typographyFamilyName(typography_.family),
      std::to_string(typography_.size)+"pt",
      std::to_string(preferences_.linePercent)+"%",
      std::to_string(preferences_.margin)+"px",
      preferences_.alignment?"Justify":"Book default",
      preferences_.hyphenation?"On":"Off",
      preferences_.embeddedStyle?"On":"Off",
      nightShown()?"On":"Off",
      "Save page","Saved pages","Browse book","Footnotes / links",
      hasLinkHistory()?"Go back":"No previous link","Highlight / define",
      "Save position","Use remote position",
      preferences_.focusReading?"On":"Off",
      preferences_.autoTurnSeconds?std::to_string(preferences_.autoTurnSeconds)+"s":"Off",
      std::to_string(bookPercent())+"%",
      std::string("v")+BOOKS_VERSION,
      std::to_string(dictionaryCount())+" "+books::tr("installed"),
      "To Clippings",
      searchMatches_.empty()?"Enter text":"Search matches",
      preferences_.bookFonts?"On":"Off",
      nightShown()?"Light only":books::pageWarmthChoices[preferences_.pageWarmth].label,
      preferences_.smoothText?"On":"Off",
      preferences_.timeLeft?"On":"Off",
      "Kavita"
    };
    static_assert(sizeof(labels)/sizeof(labels[0])==kItems,"one label per row");
    static_assert(sizeof(values)/sizeof(values[0])==kItems,"one value per row");
    for(int row=0;row<L::rows() && first+row<listed;++row) {
      const int item=rows[first+row];
      const int y=L::rowY(row);
      const bool active=selected==item;
      // Invert the completed row, including the glyph pixels, after drawing.
      // Separate columns prevent long values from colliding with labels.
      // English: the bitmap font, cut by characters; translated: the reading
      // font's glyphs, cut by width at the value column.
      const bool english=!books::uiTranslated() && !books::uiTheme().active();
      const std::string label=english?clippedLabel(labels[item],16):books::trTitle(labels[item]);
      const int labelEnd=L::textX()+menuTextWidth(label.c_str(),2);
      const std::string value=english?clippedLabel(values[item],12):
          fitMenuText(books::trTitle(values[item]),L::valueRight()-labelEnd-12);
      // The value sits on the right, as Q2 Pod's rows; a long one starts
      // just after its label and is cut at the right edge.
      const int valueX=std::max(labelEnd+12,L::valueRight()-menuTextWidth(value.c_str(),2));
      drawMenuText(L::textX(),L::textTop(y,16),label.c_str(),2,valueX-8);
      drawMenuText(valueX,L::textTop(y,16),value.c_str(),2,L::valueRight()+4);
      if(active)invertMenuRect(0,y,L::kWidth,L::rowH());
      else if(!books::uiClassic())books::paintSecond(display_,valueX,y,L::kWidth-valueX,L::rowH());
    }
    books::paintScroll(display_,first,L::rows(),listed,L::barH());
    if(!typographyNotice_.empty())paintListNotice(books::tr(typographyNotice_));
    display_.displayBuffer();
  }
  bool loadSpine(int index,int direction) {
    const int oldSpine=currentSpine_;
    const size_t oldPage=currentPage_;
    auto oldPages=std::move(pages_);
    auto oldSection=std::move(upstreamSection_);
    const int n=metadata().getSpineCount();
    while(index>=0 && index<n) {
      if(upstreamEpub_ && index<upstreamEpub_->getSpineItemsCount()) {
        auto section=std::make_unique<Section>(upstreamEpub_,index,renderer_);
        const ReaderRenderSpec spec=upstreamSpec();
        // Restore complete/partial pages immediately. On a cache miss
        // build only until the first page is available; the event loop will
        // grow the original Section in bounded increments between inputs.
        const bool cached=section->loadSectionFile(spec);
        bool usable=cached && section->pageCount>0;
        if(!cached && section->startBuild(spec)) {
          while(section->isBuilding() && section->pageCount==0) {
            if(!section->buildSomeMore(1))break;
          }
          usable=section->pageCount>0;
        } else if(cached && section->isPartial() && section->startBuild(spec)) {
          // Partial's cached pages remain immediately readable while the
          // next incremental pass rebuilds its page LUT in the background.
          usable=true;
        }
        if(usable) {
          // Reading backwards across a spine requires its *actual* last
          // page, never the partial watermark.
          if(direction<0 && section->isBuilding()) {
            if(!section->buildSomeMore(0))usable=false;
          }
        }
        if(usable) {
          upstreamSection_=std::move(section);
          currentSpine_=index;
          currentPage_=direction<0?upstreamSection_->pageCount-1:0;
          pages_.clear();
          std::printf("Books original Section: spine %d/%d, %zu page(s)%s\n",
              index+1,n,pageCount(),
              upstreamSection_->isBuilding()?" (incremental)":"");
          return true;
        }
        std::fprintf(stderr,
           "Books: original Section could not lay out spine %d; falling back\n",index+1);
      }
      const auto entry=metadata().getSpineEntry(index);
      std::vector<Paragraph> paragraphs;
      if(parseChapter(archive_,packagePath_,entry.href,paragraphs) &&
         paginate(paragraphs)) {
        upstreamSection_.reset();
        currentSpine_=index;
        currentPage_=direction<0?pages_.size()-1:0;
        std::printf("Books legacy fallback: spine %d/%d, %zu page(s)\n",
            index+1,n,pages_.size());
        return true;
      }
      index+=direction;
    }
    pages_=std::move(oldPages);
    upstreamSection_=std::move(oldSection);
    currentPage_=oldPage;
    currentSpine_=oldSpine;
    return false;
  }
  bool buildNextPages(int maxPages=1) {
    if(!upstreamSection_ || !upstreamSection_->isBuilding())return false;
    const size_t before=pageCount();
    if(!upstreamSection_->buildSomeMore(maxPages)) {
      std::fprintf(stderr,"Books: incremental Section failed; preserving book via fallback\n");
      const int spine=currentSpine_;
      const size_t page=currentPage_;
      if(!loadLegacyMetadata())return false;
      upstreamSection_.reset();
      upstreamEpub_.reset();
      if(loadSpine(spine,1)) {
        currentPage_=std::min(page,pageCount()-1);
        persistPosition();
      }
      return true;
    }
    if(!upstreamSection_->isBuilding())
      std::printf("Books Section completed: %zu pages\n",pageCount());
    return pageCount()!=before;
  }
  bool isBuilding() const {return upstreamSection_ && upstreamSection_->isBuilding();}
  // Keep only a short page-ahead window warm. For long EPUB chapters the
  // old continuous 90ms parser loop kept reading/writing SD and using CPU
  // even when the reader spent minutes on the same page.
  bool needsPagePrefetch() const {
    return isBuilding() && pageCount()<=currentPage_+5;
  }
  size_t estimatedPages() const {
    return upstreamSection_?upstreamSection_->estimatedTotalPages():pageCount();
  }
  bool atBookEnd() const {
    return currentSpine_+1>=metadata().getSpineCount() && !isBuilding() &&
           currentPage_+1>=pageCount();
  }
  void startReadingStatistics() {
    readingStats_=std::make_unique<books::ReadingStatistics>();
    const auto progress=books::positionFile(bookPath_);
    statsBookId_=progress.substr(progress.size()-16);
    statsBookTitle_=shelfDetails().title;
    if(statsBookTitle_.empty()) {
      statsBookTitle_=bookPath_.substr(bookPath_.find_last_of('/')+1);
      const size_t extension=statsBookTitle_.find_last_of('.');
      if(extension!=std::string::npos)statsBookTitle_.resize(extension);
    }
    statsBookTitle_=clippedLabel(statsBookTitle_,58);
    std::replace_if(statsBookTitle_.begin(),statsBookTitle_.end(),
        [](char c){return c=='\r' || c=='\n' || c=='\t';},' ');
    readingStats_->startSession();
  }

  void sampleReadingStatistics(bool pageShowing,books::ReadingSample now=books::readingSample()) {
    if(!readingStats_)return;
    if(statsPanelCheck_!=now.steady) {
      statsPanelCheck_=now.steady;
      char state[128]{};
      statsPanelOn_=!books::readSmallFile(books::sysPath("/mnt/data/q2-state"),state,sizeof state) ||
          (std::strstr(state,"screen:off")==nullptr && std::strstr(state,"power:suspending")==nullptr);
    }
    readingSession_.observe(*readingStats_,statsBookId_,statsBookTitle_,now,
        pageShowing && statsPanelOn_ && lastRenderOk_,currentSpine_,currentPage_);
    (void)readingStats_->save(false);
  }

  void readingInteraction() {readingSession_.interact();}

  void creditForwardPage(bool endOfChapter,bool last) {
    constexpr uint32_t chapterEnd=std::numeric_limits<uint32_t>::max();
    const uint32_t page=static_cast<uint32_t>(currentPage_);
    const auto start=upstreamSection_?upstreamSection_->getVisibleTextOffsetForPage(page):std::nullopt;
    const auto end=endOfChapter?std::optional<uint32_t>(chapterEnd):
        upstreamSection_?upstreamSection_->getVisibleTextOffsetForPage(page+1):std::nullopt;
    const bool text=start && end && *start<*end && !(endOfChapter && *start==0 && page>0);
    // Keep fallback page numbers distinct from the chapter's text ranges.
    // A changed fallback pagination cannot be compared to previous reads.
    const uint64_t layout=static_cast<uint64_t>(upstreamSection_?upstreamFontId_:fontIdForTypography(typography_))*
        100000000ULL+static_cast<uint64_t>(preferences_.linePercent)*100000+
        static_cast<uint64_t>(preferences_.margin)*1000+
        static_cast<uint64_t>(preferences_.alignment)*100+
        8*preferences_.focusReading+4*preferences_.hyphenation+2*preferences_.embeddedStyle+
        (upstreamSection_?1:0)+1;
    const bool imagePage=upstreamSection_ && !text;
    readingStats_->finishPage(readingSession_.day(),statsBookId_,statsBookTitle_,
        currentSpine_*2+imagePage,text?0:layout,text?*start:page,text?*end:page+1,last);
  }

  void finishReadingStatistics() {
    if(readingStats_ && readingSession_.readPage() && atBookEnd())
      creditForwardPage(true,true);
  }

  bool move(int direction,bool trackReading=false) {
    if(direction>0 && currentPage_+1>=pageCount() && isBuilding()) {
      // Lay out until the next page exists, for up to 2 s: a press that came
      // before the prefetch was dropped, so fast turns lost pages. Never
      // skip unread content: past the bound the turn waits for the next press.
      const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
      do (void)buildNextPages(2);
      while(isBuilding() && currentPage_+1>=pageCount() && !interrupted &&
            std::chrono::steady_clock::now()<until);
      if(isBuilding() && currentPage_+1>=pageCount())return false;
    }
    const bool credit=direction>0 && trackReading && readingStats_ && readingSession_.readPage();
    if(direction>0 && currentPage_+1<pageCount()) {
      if(credit)creditForwardPage(false,false);
      ++currentPage_;persistPosition();return true;
    }
    if(direction<0 && currentPage_>0) { --currentPage_; persistPosition(); return true; }
    if(credit && !interrupted)creditForwardPage(true,atBookEnd());
    const bool changed=loadSpine(currentSpine_+direction,direction);
    if(changed)persistPosition();
    return changed;
  }
  // Q2 Pod's theme is dark when its page colour is: Modern, Minimal, or
  // Classic with Light Mode off. No theme reads as light.
  static bool systemDark() {
    const auto& t=books::uiTheme();
    if(!t.active())return false;
    const uint32_t c=t.box;
    return (((c>>16)&255u)*299u+((c>>8)&255u)*587u+(c&255u)*114u)/1000u<128u;
  }
  bool nightShown() const {return books::nightActive(preferences_,systemDark());}
  // Page colours. Night mode is a dark page whatever the theme: the theme's
  // own colours when they match, else its ink and paper swapped. The page is
  // never inverted, so smooth text and the theme's zones stay as drawn.
  void applyPagePalette() {
    const auto& t=books::uiTheme();
    const bool darkTheme=systemDark();
    const bool night=books::nightActive(preferences_,darkTheme);
    const uint32_t tint=books::readingPaperTint(preferences_,darkTheme);
    if(tint) {
      const uint32_t ink=t.active()?(darkTheme?t.box:t.title):books::Q2Display::kDefaultLightInk;
      display_.setPalette(ink,tint);
    } else if(t.active()) {
      if(night!=darkTheme)display_.setPalette(t.box,t.title);
      else display_.setPalette(t.title,t.box);
    } else display_.clearPalette();
    display_.setInverted(!t.active() && night);
  }
  // Menus and dialogs: always the system's theme colours.
  void applyMenuPalette() {
    display_.clearPalette();
    books::applyThemePalette(display_);
    display_.setInverted(false);
  }
  // Book progress in parts per million, weighted by chapter size as upstream
  // CrossPoint's Epub::calculateProgress is: the chapters' cumulative XHTML
  // sizes, plus the place within this chapter (the saved-position fraction).
  uint32_t bookProgressPpm() const {
    const int spines=metadata().getSpineCount();
    if(spines<=0 || currentSpine_<0)return 0;
    if(atBookEnd())return 1000000u;  // the last page reads 100 %, not 99
    const uint64_t total=metadata().getCumulativeSize(spines-1);
    const uint64_t before=currentSpine_>0?metadata().getCumulativeSize(currentSpine_-1):0;
    const uint64_t here=metadata().getCumulativeSize(currentSpine_);
    if(total==0) {  // no sizes: chapters weigh the same
      return static_cast<uint32_t>((static_cast<uint64_t>(currentSpine_)*1000000u+
          currentPosition().fractionPpm)/spines);
    }
    const uint64_t at=before+(here-before)*currentPosition().fractionPpm/1000000u;
    return static_cast<uint32_t>(std::min<uint64_t>(1000000u,at*1000000u/total));
  }
  int bookPercent() const { return static_cast<int>(bookProgressPpm()/10000u); }
  const std::string& notice() const {return typographyNotice_;}
  void announce(const char* text) {typographyNotice_=text;}
  // RD-01: open the page at a book position (0-100 %). The chapter is the one
  // holding that share of the book's text, and the page is placed within it
  // the same way a saved position is carried across a layout change.
  bool goToBookPercent(int percent) {
    return goToBookPpm(static_cast<uint32_t>(std::clamp(percent,0,100))*10000u);
  }
  bool goToBookPpm(uint32_t ppm) {
    ppm=std::min(ppm,1000000u);
    const int spines=metadata().getSpineCount();
    if(spines<=0)return false;
    const uint64_t total=metadata().getCumulativeSize(spines-1);
    int spine=0;uint32_t within=0;
    if(total==0) {
      const uint64_t scaled=static_cast<uint64_t>(ppm)*spines;  // ppm of spines
      spine=static_cast<int>(std::min<uint64_t>(spines-1,scaled/1000000u));
      within=static_cast<uint32_t>(scaled-static_cast<uint64_t>(spine)*1000000u);
    } else {
      const uint64_t target=total*ppm/1000000u;
      while(spine<spines-1 && metadata().getCumulativeSize(spine)<=target)++spine;
      const uint64_t before=spine>0?metadata().getCumulativeSize(spine-1):0;
      const uint64_t size=metadata().getCumulativeSize(spine)-before;
      within=size?static_cast<uint32_t>(std::min<uint64_t>(999999u,(target-before)*1000000u/size)):0;
    }
    if(ppm>=999000u) {  // the book's last page, not the last chapter's first
      if(!loadSpine(spines-1,-1))return false;
      persistPosition(true);
      return true;
    }
    if(!loadSpine(spine,1) || currentSpine_!=spine)return false;
    books::ReadingPosition place{spine,0,upstreamSection_?'l':'o',0,within};
    placeSavedPosition(place);
    clearRasterCache();
    persistPosition(true);
    return true;
  }
  // Reading settings -> Dictionaries: each installed dictionary, on or off.
  void showDictionaryList(int selected) {
    using L=books::MenuLayout;
    const auto names=books::dictionaryNames();
    const auto off=books::disabledDictionaries();
    paintListBar("Dictionaries");
    if(names.empty()) {
      const int step=books::uiMetrics().detailPx+6;
      int y=L::rowY(0)+16;
      for(const char* line:{"None installed.","Put StarDict folders in",".books/dictionaries or Dictionaries"}) {
        drawDetailText(L::textX(),y,line);
        y+=step;
      }
    }
    const int count=static_cast<int>(names.size());
    const int first=L::first(selected,count);
    for(int row=0;row<L::rows() && first+row<count;++row) {
      const int item=first+row,y=L::rowY(row);
      const bool on=std::find(off.begin(),off.end(),names[item])==off.end();
      const char* value=on?"On":"Off";
      const int valueX=L::valueRight()-menuTextWidth(value,2);
      drawMenuText(L::textX(),L::textTop(y,16),clippedLabel(names[item],22).c_str(),2,valueX-8);
      drawMenuText(valueX,L::textTop(y,16),value,2,L::valueRight()+4);
      if(item==selected)invertMenuRect(0,y,L::kWidth,L::rowH());
      else if(!books::uiClassic())books::paintSecond(display_,valueX,y,L::kWidth-valueX,L::rowH());
    }
    books::paintScroll(display_,first,L::rows(),count,L::barH());
    display_.displayBuffer();
  }
  // Toggle dictionary |index| of dictionaryNames(); false if none.
  bool toggleDictionary(int index) {
    const auto names=books::dictionaryNames();
    if(index<0 || index>=static_cast<int>(names.size()))return false;
    auto off=books::disabledDictionaries();
    const auto at=std::find(off.begin(),off.end(),names[index]);
    if(at==off.end())off.push_back(names[index]);else off.erase(at);
    return books::saveDisabledDictionaries(off);
  }
  // M3: highlights and bookmarks to Clippings/<title>.txt on the card.
  bool exportNotes() {
    const auto& info=metadata().coreMetadata;
    std::string written;int count=0;
    const bool ok=books::exportClippings(bookPath_,info.title,info.author,[&](int spine) {
      std::string name;
      if(upstreamEpub_ && upstreamEpub_->getTocItemsCount()>0) {
        const int toc=upstreamEpub_->getTocIndexForSpineIndex(spine);
        if(toc>=0)name=chapterName(static_cast<size_t>(toc));
      }
      return name.empty()?"Chapter "+std::to_string(spine+1):name;
    },written,count);
    typographyNotice_=ok?"Saved "+std::to_string(count)+" notes to "+written.substr(written.find("Clippings")):
        count==0?"No highlights or bookmarks yet":"Cannot write Clippings";
    return ok;
  }
  int dictionaryCount() const {return static_cast<int>(books::dictionaryNames().size());}
  void showAbout() {
    paintListBar((std::string("Books ")+BOOKS_VERSION).c_str());
    const int step=books::uiThemed()?24:19;
    int y=books::MenuLayout::barH()+16;
    for(const char* line:books::kAboutLines) {
      const bool small=!line[0] || std::strncmp(line,"github",6)==0 || std::strncmp(line,"MIT",3)==0;
      if(small)drawDetailText(38,y+(line[0]?4:0),line,360);
      else drawMenuText(38,y,line,2,360);
      if(small && line[0])books::paintSecond(display_,0,y,375,step);
      y+=!line[0]?8:step;
    }
    display_.displayBuffer();
  }
  void showPercentDialog(int percent) {
    paintListBar("Go to percent");
    const std::string value=std::to_string(std::clamp(percent,0,100))+"%";
    drawMenuText((375-menuTextWidth(value.c_str(),3))/2,130,value.c_str(),3);
    const int filled=static_cast<int>(3.15f*std::clamp(percent,0,100));
    if(books::uiThemed())books::paintProgress(display_,30,172,315,16,filled);
    else {
      renderer_.drawLine(30,180,345,180,true);
      renderer_.fillRect(30,177,filled,7,true);
    }
    display_.displayBuffer();
  }
  // Minutes to the chapter's end at this reader's own pace: the active seconds
  // and pages read of this book or, before it has enough, of every book.
  // -1 while the pace is unknown. The page shown counts as unread.
  int chapterMinutesLeft() const {
    if(!readingStats_)return -1;
    const double pace=readingStats_->secondsPerPage(statsBookId_);
    if(pace<=0)return -1;
    const size_t pages=std::max(pageCount(),estimatedPages());
    if(pages<=currentPage_)return -1;
    return static_cast<int>(std::min(999.,std::ceil(static_cast<double>(pages-currentPage_)*pace/60.)));
  }
  // RD-06: page within the chapter (an estimate while it is still laid out)
  // and the book percentage, beside a byte-weighted progress bar.
  void drawProgress() {
    const int totalChapters=metadata().getSpineCount();
    if(totalChapters<=0 || currentSpine_<0)return;
    using L=books::MenuLayout;
    const size_t pages=std::max<size_t>(1,estimatedPages());
    const int minutes=preferences_.timeLeft?chapterMinutesLeft():-1;
    const std::string label=std::to_string(currentPage_+1)+"/"+
        (isBuilding()?"~":"")+std::to_string(pages)+"  "+
        (minutes<0?std::string():"~"+std::to_string(minutes)+" "+books::tr("min")+"  ")+
        std::to_string(bookPercent())+"%";
    status_=books::readDeviceStatus();
    // Top band, as Q2 Pod's bar: the book on the left, the clock centred, the
    // battery on the right. Bottom band: the progress bar and the page. Both
    // keep clear of the Q2's rounded corners (MenuLayout::cornerX).
    constexpr int kTopText=16,kBottomText=290,kTextH=10,kIconW=16;
    renderer_.fillRect(0,0,375,TOP,false);
    renderer_.fillRect(0,BOTTOM,375,SCREEN_H-BOTTOM,false);
    const int topInset=L::cornerX(kTopText,kTextH);
    const std::string clock=books::clockLabel(status_,books::q2Look().clock24);
    const std::string battery=books::batteryLabel(status_);
    const int clockW=menuTextWidth(clock.c_str(),1);
    const int clockX=(375-clockW)/2;
    drawMenuText(clockX,kTopText,clock.c_str(),1,clockX+clockW+4);
    if(!battery.empty()) {
      const int iconX=375-topInset-kIconW;
      drawBatteryIcon(iconX,kTopText,status_);
      const int textX=iconX-4-menuTextWidth(battery.c_str(),1);
      drawMenuText(textX,kTopText,battery.c_str(),1,iconX);
    }
    // The book's title only when the UI faces have all its letters (a title
    // in a script they lack is left out rather than drawn as boxes).
    const std::string title=std::string(metadata().coreMetadata.title);
    if(!title.empty() && books::UiText::instance().drawable(title))
      drawMenuText(topInset,kTopText,title.c_str(),1,clockX-12);
    const int bottomInset=L::cornerX(kBottomText,kTextH);
    const int labelX=375-bottomInset-menuTextWidth(label.c_str(),1);
    const int barStart=bottomInset;
    const int barEnd=std::max(barStart+20,labelX-10);
    const float progress=bookProgressPpm()/1000000.0f;
    const int filled=static_cast<int>(progress*static_cast<float>(barEnd-barStart));
    renderer_.drawLine(barStart,kBottomText+5,barEnd,kBottomText+5,true);
    if(filled>0)renderer_.fillRect(barStart,kBottomText+3,filled,3,true);
    drawMenuText(labelX,kBottomText,label.c_str(),1,375-bottomInset+4);
  }
  // A 16x9 battery: body, tip, fill, and a bolt while charging (each bolt
  // pixel the opposite of what is under it, so it shows on fill or not).
  void drawBatteryIcon(int x,int y,const books::DeviceStatus& status) {
    renderer_.drawRect(x,y,14,9,true);
    renderer_.fillRect(x+14,y+2,2,5,true);
    const int fill=books::batteryFill(status.battery,10);
    if(fill>0)renderer_.fillRect(x+2,y+2,fill,5,true);
    if(status.charging) {
      static constexpr int8_t kBolt[][2]={{8,1},{7,2},{6,3},{5,4},{6,4},{7,4},{8,4},
                                          {9,4},{8,5},{7,6},{6,7}};
      for(const auto& p:kBolt)renderer_.drawPixel(x+p[0],y+p[1],p[0]>=2+fill);
    }
  }
  // Q2 Pod's list page (MenuLayout): a clear screen and the bar.
  void paintListBar(const char* title) {
    using L=books::MenuLayout;
    renderer_.clearScreen(0xff);
    applyMenuPalette();
    if(!books::drawBarTitle(display_,books::trTitle(title),L::barH()))
      drawMenuText((L::kWidth-menuTextWidth(title,2))/2,8,title,2,L::kWidth-L::cornerX(8,16));
    books::paintBar(display_,0,0,L::kWidth,L::barH());
  }
  // A notice (a setting's result); no control hints: the wheel, Centre and
  // Back work as everywhere on the Q2. Without a theme, under the rows and
  // clear of the rounded bottom corners.
  void paintListNotice(const std::string& notice) {
    using L=books::MenuLayout;
    if(notice.empty())return;
    if(books::uiThemed())return books::paintToast(display_,notice);
    const int top=L::footerY()+8,inset=L::cornerX(top,12);
    drawMenuText(inset,top,clippedLabel(notice,56).c_str(),1,L::kWidth-inset);
  }

  // True when the clock's minute or the battery changed since the footer was
  // drawn: the idle loop then presents the page again.
  bool statusChanged() const {return books::readDeviceStatus()!=status_;}
  void cachePageJpegs(const Page& page,std::vector<ColorImage>& images) {
    size_t remaining=HalDisplay::PIXELS;
    for(const auto& element:page.elements) {
      if(element->getTag()!=TAG_PageImage)continue;
      const auto& block=static_cast<const PageImage&>(*element).getImageBlock();
      const auto& source=block.getSourcePath();
      const auto dot=source.find_last_of('.');
      if(dot==std::string::npos)continue;
      std::string ext=source.substr(dot);
      std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char c){
        return static_cast<char>(std::tolower(c));});
      if(ext!=".jpg" && ext!=".jpeg")continue;
      ColorImage image{element->xPos+preferences_.margin,element->yPos+TOP,
                       block.getWidth(),block.getHeight(),{}};
      if(image.x<0 || image.y<TOP || image.w<=0 || image.h<=0 ||
         image.x+image.w>HalDisplay::DISPLAY_WIDTH || image.y+image.h>BOTTOM)continue;
      const size_t area=size_t(image.w)*image.h;
      if(area>remaining)continue;
      size_t bytes=0;
      if(!archive_.getInflatedFileSize(source.c_str(),&bytes) || bytes<16 ||
         bytes>4u*1024u*1024u)continue;
      const std::unique_ptr<uint8_t,decltype(&std::free)> data(
          archive_.readFileToMemory(source.c_str(),&bytes,false),&std::free);
      unsigned char* decoded=nullptr;
      unsigned width=0,height=0;
      if(!data || !booksDecodeJpegRgb(data.get(),bytes,&decoded,&width,&height))continue;
      const std::unique_ptr<uint8_t,decltype(&std::free)> rgb(decoded,&std::free);
      image.pixels.resize(area);
      for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x) {
        const auto* pixel=rgb.get()+3*(size_t(y*height/image.h)*width+x*width/image.w);
        image.pixels[size_t(y)*image.w+x]=uint16_t((pixel[0]&248u)<<8 | (pixel[1]&252u)<<3 | pixel[2]>>3);
      }
      remaining-=area;
      images.push_back(std::move(image));
    }
  }
  void cacheRenderedPage(const Page* page=nullptr) {
    const uint8_t* framebuffer=display_.getFrameBuffer();
    if(!framebuffer || currentSpine_<0)return;
    auto& slot=rasterCache_[nextRasterSlot_++%rasterCache_.size()];
    slot.spine=currentSpine_;
    slot.page=currentPage_;
    slot.pixels.assign(framebuffer,framebuffer+HalDisplay::BUFFER_SIZE);
    slot.alpha.assign(display_.coverageAlpha(),display_.coverageAlpha()+HalDisplay::PIXELS);
    slot.expect.assign(display_.coverageExpect(),display_.coverageExpect()+HalDisplay::PIXELS);
    slot.jpegs.clear();
    if(page && page->hasImages())cachePageJpegs(*page,slot.jpegs);
  }
  // Smooth text: renders the page twice more in the engine's grayscale modes
  // (as upstream CrossPoint does for e-ink anti-aliasing) and keeps the two
  // planes, so the LCD can show each glyph edge at its true coverage instead
  // of solid ink. The BW page is put back unchanged. BOOKS_SMOOTH_TEXT=0
  // turns it off.
  template<typename PagePtr>
  void captureGrayPlanes(const PagePtr& page) {
    if(!smoothTextOn())return;
    grayPass(page);
    drawSmoothGlyphs(page);
  }
  bool smoothTextOn() const {
    static const bool enabled=[]{
      const char* v=std::getenv("BOOKS_SMOOTH_TEXT");
      return !(v && std::strcmp(v,"0")==0);
    }();
    return enabled && preferences_.smoothText && display_.getFrameBuffer();
  }
  // A new page with smooth text, shown as captureGrayPlanes leaves it but for
  // less work: CrossPoint's version of a glyph that FreeType draws is left
  // out from the start, not drawn three times and painted out. A page of the
  // reading font alone then takes two passes; one with images or another
  // script's text takes the two grey ones as well.
  template<typename PagePtr>
  bool renderSmoothPage(const PagePtr& page) {
    if(referenceDraw_ || smoothGlyphs_.empty() || !smoothTextOn())return false;
    using Mode=GfxRenderer::GlyphHookMode;
    renderer_.clearScreen(0xff);
    (void)smoothGlyphs_.takeOthers();
    renderer_.setGlyphHook(&smoothGlyphs_,Mode::Skip);
    page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
    if(smoothGlyphs_.takeOthers() || page->hasImages())grayPass(page);
    renderer_.setGlyphHook(&smoothGlyphs_,Mode::Draw);
    page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
    renderer_.setGlyphHook(nullptr,Mode::Off);
    return pageHasVisibleInk();
  }
  template<typename PagePtr>
  void grayPass(const PagePtr& page) {
    uint8_t* framebuffer=display_.getFrameBuffer();
    std::vector<uint8_t> bw(framebuffer,framebuffer+HalDisplay::BUFFER_SIZE);
    renderer_.clearScreen(0x00);
    renderer_.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
    page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
    renderer_.copyGrayscaleLsbBuffers();
    renderer_.clearScreen(0x00);
    renderer_.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
    page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
    renderer_.copyGrayscaleMsbBuffers();
    renderer_.setRenderMode(GfxRenderer::BW);
    std::memcpy(framebuffer,bw.data(),bw.size());
    display_.setGrayPage(framebuffer);
  }
  void render() {
    display_.clearZones();  // a cached page is copied, not cleared
    uint8_t* framebuffer=display_.getFrameBuffer();
    constexpr size_t kBytes=HalDisplay::BUFFER_SIZE;
    if(framebuffer) {
      for(const auto& cached:rasterCache_)
        if(cached.spine==currentSpine_ && cached.page==currentPage_ &&
           cached.pixels.size()==kBytes) {
          std::memcpy(framebuffer,cached.pixels.data(),kBytes);
          if(cached.alpha.size()==HalDisplay::PIXELS && cached.expect.size()==HalDisplay::PIXELS)
            display_.restoreCoverage(cached.alpha.data(),cached.expect.data());
          else display_.clearCoverage();
          lastRenderOk_=true;
          drawProgress();
          applyPagePalette();
          paintHighlightOverlay();
          return;
        }
    }
    if(upstreamSection_) {
      auto page=upstreamSection_->loadPage(static_cast<int>(currentPage_));
      if(!page) {
        lastRenderOk_=false;
        // An incomplete or transiently unreadable Section page is NOT a
        // successful blank page. Preserve the previous framebuffer and retry
        // on the next draw instead of permanently caching an empty raster.
        std::fprintf(stderr,
            "Books: page %zu in spine %d unavailable; refusing blank cache\n",
            currentPage_,currentSpine_);
        return;
      }
      if(renderSmoothPage(page)) {
        lastRenderOk_=true;
        cacheRenderedPage(page.get());
        drawProgress();
        applyPagePalette();
        paintHighlightOverlay();
        return;
      }
      renderer_.clearScreen(0xff);
      page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
      // If a long session evicted a glyph cache in an unusable state, make
      // exactly one fresh attempt rather than recording an all-white raster
      // in the three-page cache (which persisted until the app restarted).
      if(!pageHasVisibleInk()) {
        fontCache_.clearCache();
        renderer_.clearScreen(0xff);
        page->render(renderer_,upstreamFontId_,preferences_.margin,TOP);
      }
      lastRenderOk_=pageHasVisibleInk();
      if(lastRenderOk_)captureGrayPlanes(page);
      if(lastRenderOk_)cacheRenderedPage(page.get());
      else {
        // Direct bitmap menu glyphs work even when the SD-book font has
        // failed; leave a visible diagnostic instead of a silent white page.
        drawMenuText(20,140,"Page text unavailable",1);
        std::fprintf(stderr,"Books: no body ink after glyph retry at spine %d page %zu\n",
                     currentSpine_,currentPage_);
      }
      drawProgress();
      applyPagePalette();
      paintHighlightOverlay();
      return;
    }
    if(currentPage_>=pages_.size()) {
      std::fputs("Books: legacy page unavailable; preserving current framebuffer\n",stderr);
      return;
    }
    renderer_.clearScreen(0xff);
    const auto& page=pages_[currentPage_];
    for (const auto& line:page.lines)
      line.block->render(renderer_,1,preferences_.margin,line.y);
    // 4x4 ordered Bayer halftone; preserve image detail on Q2's 1-bit surface.
    static constexpr uint8_t bayer[4][4]={
      {0,8,2,10},{12,4,14,6},{3,11,1,9},{15,7,13,5}};
    for(const auto& image:page.images) {
      for(int dy=0;dy<image.height;++dy) {
        const size_t sy=static_cast<size_t>(dy)*image.png.height/image.height;
        for(int dx=0;dx<image.width;++dx) {
          const size_t sx=static_cast<size_t>(dx)*image.png.width/image.width;
          const unsigned gray=image.png.gray[sy*image.png.width+sx];
          const unsigned threshold=static_cast<unsigned>(bayer[dy&3][dx&3])*16u+8u;
          if(gray<threshold)renderer_.drawPixel(image.x+dx+(preferences_.margin-14),image.y+dy,true);
        }
      }
    }
    cacheRenderedPage();
    drawProgress();
    applyPagePalette();
    paintHighlightOverlay();
  }
  bool composeReadingColor(std::vector<uint32_t>& frame) {
    if(!lastRenderOk_)return false;
    for(const auto& slot:rasterCache_) {
      if(slot.spine!=currentSpine_ || slot.page!=currentPage_ || slot.jpegs.empty())continue;
      frame.resize(HalDisplay::PIXELS);
      if(!display_.composeColorFrame(frame.data(),frame.size()))return false;
      for(const auto& image:slot.jpegs) {
        for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x) {
          const size_t offset=size_t(image.y+y)*HalDisplay::DISPLAY_WIDTH+image.x+x;
          frame[offset]=0xff000000u|books::flow::rgb(image.pixels[size_t(y)*image.w+x]);
        }
      }
      return true;
    }
    return false;
  }
  void present() {
    const auto drawStart=ReaderClock::now();
    const size_t slot=nextRasterSlot_;
    render();
    if(auto& times=slot==nextRasterSlot_?pageDraws.cached:pageDraws.drawn;pageDraws.enabled && times.size()<20000)
      times.push_back(static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
          ReaderClock::now()-drawStart).count()));
    if(searchPreview()) {
      books::paintToast(display_,books::trTitle("Read from here"),kHintY);
      if(!books::uiThemed()) {
        renderer_.fillRect(38,272,299,35,false);
        drawMenuText(50,282,"Read from here",2,326);
      }
    }
    std::vector<uint32_t> frame;
    if(!composeReadingColor(frame) || !display_.presentColorFrame(frame.data(),frame.size()))
      display_.displayBuffer();
  }
  // smooth: write each pixel at its smooth-text level (as the LCD shows it)
  // instead of plain black and white.
  // What is on screen now; |draw| renders the page first.
  bool saveShown(const std::string& path,bool draw) {
    if(draw)render();
    std::vector<uint8_t> levels(HalDisplay::PIXELS);
    if(!display_.currentAlpha(levels.data()))return false;
    FILE* f=std::fopen(path.c_str(),"wb");
    if(!f)return false;
    bool ok=std::fprintf(f,"P5\n%d %d\n255\n",int(HalDisplay::DISPLAY_WIDTH),int(HalDisplay::DISPLAY_HEIGHT))>0;
    for(auto& level:levels)level=static_cast<uint8_t>(255-level);
    ok=std::fwrite(levels.data(),1,levels.size(),f)==levels.size() && ok;
    return std::fclose(f)==0 && ok;
  }
  bool savePgm(const std::string& path,bool smooth=false) {
    render();
    auto* pixels=display_.getFrameBuffer();
    std::vector<uint8_t> levels;
    if(smooth) {
      levels.resize(static_cast<size_t>(375)*SCREEN_H);
      if(!display_.currentAlpha(levels.data()))levels.clear();
    }
    std::FILE* file=std::fopen(path.c_str(),"wb");
    if(!file) return false;
    bool ok=std::fprintf(file,"P5\n375 320\n255\n")>0;
    for (int y=0;ok && y<SCREEN_H;++y) {
      for (int x=0;x<375;++x) {
        bool paper=(pixels[y*47+x/8]&(0x80u>>(x&7)))!=0;
        unsigned char c=paper?255:0;
        if(!levels.empty())c=static_cast<unsigned char>(255-levels[static_cast<size_t>(y)*375+x]);
        if(std::fwrite(&c,1,1,file)!=1){ok=false;break;}
      }
    }
    if(std::fclose(file)!=0)ok=false;
    return ok;
  }
  const std::vector<books::SelectedWord>& selectableWordsForTest() const {return selectedWords_;}
  // How closely the TrueType glyphs land on CrossPoint's own, like for like:
  // the intersection over union of pixels at least half covered (CrossPoint's
  // from its 4-level planes), and the shift of the coverage-weighted ink
  // centre (dx, dy in pixels). A wrong size or offset shows in both.
  // -1 when the page has no smooth glyphs.
  double smoothGlyphAgreement(size_t* pixels=nullptr,double* dx=nullptr,double* dy=nullptr) {
    cpfontAlpha_.clear();
    clearRasterCache();
    render();
    std::vector<uint8_t> now(HalDisplay::PIXELS);
    if(cpfontAlpha_.size()!=HalDisplay::PIXELS || !display_.currentAlpha(now.data()))return -1;
    size_t both=0,either=0;
    double wa=0,xa=0,ya=0,wb=0,xb=0,yb=0;
    for(int y=TOP;y<BOTTOM;++y)
      for(int x=0;x<375;++x) {
        const size_t i=static_cast<size_t>(y)*375+x;
        const unsigned a=cpfontAlpha_[i],b=now[i];
        both+=(a>=128)&&(b>=128);either+=(a>=128)||(b>=128);
        wa+=a;xa+=double(a)*x;ya+=double(a)*y;
        wb+=b;xb+=double(b)*x;yb+=double(b)*y;
      }
    if(pixels)*pixels=either;
    if(dx)*dx=wa>0&&wb>0?xb/wb-xa/wa:0;
    if(dy)*dy=wa>0&&wb>0?yb/wb-ya/wa:0;
    return either?static_cast<double>(both)/static_cast<double>(either):-1;
  }
  // Ink bounding box of the book area of the rendered page (no footer).
  bool inkBounds(int& x0,int& y0,int& x1,int& y1) {
    render();
    const uint8_t* pixels=display_.getFrameBuffer();
    if(!pixels)return false;
    x0=y0=INT32_MAX;x1=y1=-1;
    for(int y=TOP;y<BOTTOM;++y)
      for(int x=0;x<375;++x)
        if(!(pixels[y*47+x/8]&(0x80u>>(x&7)))) {
          x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);
        }
    return x1>=0;
  }
  // FNV-1a over the book area: the canvas and the coverage shown on the LCD.
  uint64_t shownPageHash() {
    render();
    std::vector<uint8_t> levels(HalDisplay::PIXELS);
    (void)display_.currentAlpha(levels.data());
    const uint8_t* pixels=display_.getFrameBuffer();
    uint64_t hash=14695981039346656037ull;
    const auto mix=[&](uint8_t byte){hash=(hash^byte)*1099511628211ull;};
    for(int y=TOP;y<BOTTOM;++y) {
      for(int x=0;x<HalDisplay::DISPLAY_WIDTH_BYTES;++x)mix(pixels[y*HalDisplay::DISPLAY_WIDTH_BYTES+x]);
      for(int x=0;x<HalDisplay::DISPLAY_WIDTH;++x)mix(levels[static_cast<size_t>(y)*HalDisplay::DISPLAY_WIDTH+x]);
    }
    return hash;
  }
  void useSmoothText(bool on) {preferences_.smoothText=on;}
  void setReferenceDraw(bool on) {referenceDraw_=on;clearRasterCache();}
  // Microseconds to draw this page anew, or from the raster cache.
  long long timeRender(bool fresh) {
    if(fresh)clearRasterCache();
    const auto start=ReaderClock::now();
    render();
    return std::chrono::duration_cast<std::chrono::microseconds>(ReaderClock::now()-start).count();
  }
  bool lastRenderSucceeded() const { return lastRenderOk_; }
  bool pageHasVisibleInk() const {
    const uint8_t* pixels=display_.getFrameBuffer();
    if(!pixels)return false;
    // Ignore progress and UI footer: only count actual rendered book area.
    for(int y=TOP;y<BOTTOM;++y)
      for(int xByte=2;xByte<44;++xByte)
        if(pixels[y*HalDisplay::DISPLAY_WIDTH_BYTES+xByte]!=0xff)
          return true;
    return false;
  }
  size_t imageCount() {
    if(upstreamSection_) {
      size_t result=0;
      for(int i=0;i<upstreamSection_->pageCount;++i) {
        auto page=upstreamSection_->loadPage(i);
        if(page)for(const auto& element:page->elements)
          if(element->getTag()==TAG_PageImage)++result;
      }
      return result;
    }
    size_t n=0;for(const auto& page:pages_)n+=page.images.size();
    return n;
  }
  void report() const {
    std::printf("Books validated %s: page %zu/%zu, spine %d/%d\n",
        bookPath_.c_str(),currentPage_+1,pageCount(),
        currentSpine_+1,metadata().getSpineCount());
  }
};


// Q2 Pod card-app launcher: the card executable receives no book-path argv.
// The Books shelf is intentionally independent of the stock reader and only
// discovers regular, non-hidden EPUB files from the SD card (one subdir deep).
using books::ShelfEntry;
using books::scanCardBooks;
std::string clippedLabel(const std::string& label,size_t maxCodepoints) {
  return books::clippedUiLabel(label,maxCodepoints);
}

class CardShelf {
  const std::vector<ShelfEntry>& books_;
  HalDisplay display_;
  GfxRenderer renderer_;
  EpdFont font_;
  books::ScriptFontFallback scriptFonts_;
  FontDecompressor decompressor_;
  FontCacheManager fontCache_;
  size_t selected_ = 0;  // index within filtered browsing rows
  size_t current_ = 0;   // index within the unfiltered library
  std::vector<size_t> visible_;
  std::vector<uint8_t> alphabetGroups_;
  struct JumpGroup {std::string label;size_t row;};
  std::vector<JumpGroup> jumpGroups_;
  size_t jumpSelection_=0;
  bool jumpOpen_=false;
  ReaderClock::time_point jumpHold_{};
  // Folders mode: the folder shown ("" is Books) and its child folders,
  // listed before its books.
  std::string root_;
  std::string folder_;
  std::vector<std::string> folders_;
  std::string searchQuery_;
  bool searchEditing_=false;
  size_t searchKey_=0;          // the keypad key the wheel is on
  books::T9Keypad keypad_;
  books::ShelfSortMode sortMode_=books::ShelfSortMode::Title;
  std::vector<books::ShelfDetails> cachedDetails_;
  std::vector<bool> detailsChecked_;
  enum class LibraryMenu {None, Tools, Info, Collections, Collection, Membership, Series, Name, StatusFilter, StatusMark};
  LibraryMenu libraryMenu_=LibraryMenu::None;
  size_t libraryChoice_=0;
  bool libraryDeleteArmed_=false;
  books::Collections collections_;
  std::string collectionName_,collectionFilter_,seriesFilter_;
  bool favoritesFilter_=false;
  books::ReadingStatusFilter statusFilter_=books::ReadingStatusFilter::All;
  std::vector<int8_t> statusCache_;
  std::vector<std::string> statusHistory_;
  std::array<size_t,4> statusCounts_{};
  books::ReadingStatus bookStatus(size_t index) {
    auto& cached=statusCache_[index];
    if(cached<0)cached=static_cast<int8_t>(books::shelfReadingStatus(books_[index].path,statusHistory_));
    return static_cast<books::ReadingStatus>(cached);
  }
  void prepareStatusCounts() {
    statusCounts_={books_.size(),0,0,0};
    for(size_t i=0;i<books_.size();++i)++statusCounts_[1+static_cast<size_t>(bookStatus(i))];
  }
  using SeriesVolume=books::SeriesVolumeRef;
  struct SeriesGroup {std::string label;std::vector<SeriesVolume> volumes;};
  std::map<std::string,SeriesGroup> series_;
  std::vector<decltype(series_)::const_iterator> seriesRows_;
  std::vector<bool> seriesChecked_;
  size_t seriesScan_=0;
  std::string collectionInput_;
  bool collectionRename_=false;
  std::string collectionCreateForBook_;
  books::ShelfBookInfo localInfo_;
  std::vector<std::string> localInfoLines_;
  size_t localInfoScroll_=0;
  bool localInfoResume_=false;
  bool localInfoFromTools_=false;
  size_t localInfoRoom_=5;
  static constexpr int INFO_X=20,INFO_Y=80,INFO_W=64,INFO_H=80;
  static constexpr int INFO_TEXT_X=96,INFO_TEXT_W=258,INFO_BODY_Y=167;
  static int infoBottom() {return actionY()-3;}
  std::vector<size_t> recentIndices_;
  size_t recentChoice_=0;
  bool recentFocus_=false;

  size_t displayedCoverIndex_=size_t(-1);
  books::FlowCover displayedColorCover_;
  std::vector<bool> artworkChecked_;
  bool browsing_ = false;
  enum class LibraryView {CoverFlow,List,Grid};
  LibraryView libraryView_=LibraryView::CoverFlow;
  bool browsed_=false;
  int gridTouchX_=-1,gridTouchY_=0;
  const char* viewLabel() const {
    switch(libraryView_) {
      case LibraryView::CoverFlow:return "Cover Flow";
      case LibraryView::List:return "List View";
      case LibraryView::Grid:return "Grid View";
    }
    return "Cover Flow";
  }
  struct FlowSlot {
    size_t index=0;
    bool used=false;
    books::FlowCover cover;
    int progress=-1;
  };
  std::array<FlowSlot,8> flowSlots_{};
  std::vector<uint32_t> flowFrame_;
  // Options -> Cover Flow settings: the covers above, the settings below.
  books::FlowLook flowLook_=books::loadFlowLook(flowLookFile());
  static std::string flowLookFile() {return books::uiStateDir()+"/cover-flow.conf";}
  bool flowSettings_=false;
  int flowSetting_=0;       // a FlowLook setting, or the reset row
  size_t flowPreview_=0;    // the cover the preview stands on
  static constexpr int FLOW_SETTING_ROWS=books::FlowLook::Count+1;
  static constexpr int FLOW_SETTINGS_Y=books::flow::bottom+4;
  size_t flowTarget() const {return flowSettings_?flowPreview_:selected_;}
  size_t flowProgressIndex_=size_t(-1);
  int flowProgressPercent_=-1;
  float flowPosition_=0;
  bool flowMoving_=false;
  bool flowTouch_=false;
  int flowTouchX_=0,flowTouchY_=0;
  float flowTouchStart_=0;
  bool flowDragged_=false;
  ReaderClock::time_point flowAt_{};
  static std::string viewFile() {return books::uiStateDir()+"/library-view.conf";}
  static LibraryView loadLibraryView() {
    FILE* f=std::fopen(viewFile().c_str(),"rb");
    if(!f)return LibraryView::CoverFlow;
    char line[32]{};
    (void)std::fgets(line,sizeof(line),f);
    std::fclose(f);
    if(std::strcmp(line,"grid\n")==0)return LibraryView::Grid;
    return std::strcmp(line,"list\n")==0?LibraryView::List:LibraryView::CoverFlow;
  }
  bool saveLibraryView() const {
    const auto path=viewFile(),tmp=path+".tmp";
    FILE* f=std::fopen(tmp.c_str(),"wb");
    if(!f)return false;
    bool ok=std::fputs(libraryView_==LibraryView::Grid?"grid\n":
                       libraryView_==LibraryView::List?"list\n":"cover\n",f)>=0;
    if(std::fflush(f)!=0)ok=false;
    if(ok&&fsync(fileno(f))!=0)ok=false;
    if(std::fclose(f)!=0)ok=false;
    if(ok&&std::rename(tmp.c_str(),path.c_str())==0)return true;
    std::remove(tmp.c_str());return false;
  }
  bool onlineMode_=false;
  bool onlineFromOptions_=false;
  std::string onlineUrl_;
  std::string onlineTitle_;
  std::vector<books::OpdsEntry> onlineEntries_;
  std::vector<std::string> onlineHistory_;
  size_t onlineSelection_=0;
  books::OpdsFeed onlineFeed_;     // links of the page shown (search, next)
  bool onlineSearching_=false;        // the keyboard is for a catalog search
  // M4: Online opens the list of saved catalogs (connected.conf); a server
  // can be added, edited and deleted there with the T9 keyboard.
  enum class OnlineScreen {Servers, Form, Catalog, Sync, Receive};
  OnlineScreen onlineScreen_=OnlineScreen::Servers;
  books::ConnectedConfig config_;
  books::OpdsServer server_;          // the catalog being browsed
  size_t serverSelection_=0;
  bool serverEditMode_=false;         // Centre on a server edits it
  books::OpdsServer form_;            // the server being added or edited
  int formIndex_=-1;                  // its place in config_, -1 when new
  size_t formSelection_=0;
  bool formDeleteArmed_=false;
  bool fieldEditing_=false;           // the keyboard edits a form field
  size_t fieldIndex_=0;
  bool syncEnabled_=false;            // the Progress sync form's switch
  std::unique_ptr<books::BookReceiver> receiver_;  // while "Receive books" is open
  std::string receiverAddress_;
  unsigned receiverVersion_=0;
  ReaderClock::time_point receiverCheck_{},receiverOpened_{};
  // A catalog book's details: its cover, title, author and description.
  bool detailsOpen_=false;
  books::OpdsEntry detailsEntry_;
  books::OpdsCover detailsCover_{};
  bool detailsOnCard_=false;
  std::vector<std::string> detailsLines_;
  size_t detailsScroll_=0;
  static constexpr int DETAILS_X=124, DETAILS_W=236;
  size_t detailsRoom_=6;  // description lines the last paint had room for
  bool searchSubmit_=false;
  int homeSelection_ = 0;
  bool optionsOpen_=false;
  int optionSelection_=0;
  enum class ActivityScreen {None, Statistics, ByBook, Goals};
  ActivityScreen activityScreen_=ActivityScreen::None;
  std::unique_ptr<books::ReadingStatistics> activityStats_;
  std::vector<const books::BookReadingTotals*> activityBooks_;
  books::ReadingGoals readingGoals_;
  size_t activityRow_=0;
  bool fontManager_=false;
  bool fontRemoveArmed_=false;
  size_t fontSelection_=0;
  std::string notice_;
  static constexpr int HOME_CARD_TOP=74,HOME_CARD_BOTTOM=165;
  static int homeTop() {return books::uiThemed()?144:171;}
  static int homeRowH() {return books::uiThemed()?books::uiMetrics().row:29;}
  static int homeRowStep() {return books::uiThemed()?books::uiMetrics().row:32;}
  static constexpr int HOME_COVER_X=18,HOME_COVER_Y=80,HOME_COVER_W=60,HOME_COVER_H=78;
  static constexpr int HOME_NAV_X=290,HOME_NAV_MID=323,HOME_CARD_RIGHT=359;
  enum Option {OptionSort,OptionView,OptionFlow,OptionFonts,OptionOnline,OptionStatistics,OptionGoals,OPTION_COUNT};
  static constexpr int JUMP_X=12,JUMP_Y=78,JUMP_W=117,JUMP_H=46;
  static constexpr size_t JUMP_COLS=3,JUMP_ROWS=4,JUMP_PAGE=JUMP_COLS*JUMP_ROWS;

 public:
  // Q2 Pod's geometry for the theme (Q2Theme.hpp's uiMetrics): the title bar,
  // the shelf's tools (Search, A-Z, Library), then rows. Without a theme, 4
  // rows of 47 px: a title line and an author line need about 45 px with
  // Vietnamese stacked marks; 5 rows of 38 px made the two lines touch.
  static constexpr int TOOLS_H=32;
  static int barH() {return books::uiThemed()?books::uiMetrics().bar:39;}
  bool tools() const {
    return browsing_ && !onlineMode_ && !searchEditing_ && !jumpOpen_ && libraryMenu_==LibraryMenu::None;
  }
  int headH() const {return !books::uiThemed()?74:barH()+(tools()?TOOLS_H:0);}
  int topY() const {return books::uiThemed()?headH():78;}
  // Rows with a second line; a menu's value sits on its row's right instead.
  bool tallRows() const {
    if(fontManager_)return true;
    return libraryMenu_==LibraryMenu::None &&
        (activityOpen()?activityScreen_!=ActivityScreen::Goals:!optionsOpen_);
  }
  int rowH() const {return tallRows() || !books::uiThemed()?books::uiMetrics().tall:books::uiMetrics().row;}
  size_t visibleRows() const {
    if(!books::uiThemed())return 4;
    // A tap below a library menu's rows turns its page.
    const int strip=libraryMenu_!=LibraryMenu::None?TOOLS_H:0;
    return static_cast<size_t>((HalDisplay::DISPLAY_HEIGHT-strip-topY())/rowH());
  }
  int footY() const {return books::uiThemed()?topY()+static_cast<int>(visibleRows())*rowH():269;}
  // The one action of a page that is not a list, its chosen row.
  static int actionY() {
    return books::uiThemed()?HalDisplay::DISPLAY_HEIGHT-8-books::uiMetrics().row:269;
  }
  // How much higher a page without rows starts than one without a theme.
  static int lift() {return books::uiThemed()?36:0;}
  explicit CardShelf(const std::vector<ShelfEntry>& books,size_t selection=0,
                     size_t current=0,
                     books::ShelfSortMode sortMode=books::ShelfSortMode::Title,
                     std::string root={}):
      books_(books),root_(std::move(root)),renderer_(display_),font_(&notosans_12_regular),
      fontCache_(renderer_.getFontMap(),renderer_.getSdCardFonts(),renderer_.getTtfFonts()) {
    sortMode_=sortMode;
    seriesChecked_.resize(books_.size());
    artworkChecked_.resize(books_.size());
    collections_=books::loadCollections();
    (void)books::restoreMovedCollectionBooks(collections_,books_);
    statusHistory_=books::loadRecentBooks();
    recentIndices_=books::recentShelfIndices(books_,statusHistory_);
    if(books_.empty())homeSelection_=1;
    libraryView_=loadLibraryView();
    statusFilter_=books::loadReadingStatusFilter();
    statusCache_.assign(books_.size(),-1);
    cachedDetails_.resize(books_.size());
    detailsChecked_.resize(books_.size(),false);
    alphabetGroups_.reserve(books_.size());
    for(const auto& book:books_)alphabetGroups_.push_back(books::alphabet::titleGroup(book.label));
    refreshVisible();
    if(!books_.empty()) {
      if(statusFilter_==books::ReadingStatusFilter::All)selected_=std::min(selection,books_.size()-1)+1;
      else selectVisiblePath(books_[std::min(selection,books_.size()-1)].path);
      current_=recentIndices_.empty()?std::min(current,books_.size()-1):recentIndices_.front();
    }
  }
  void loadShelfFonts() {
    scriptFonts_.load(renderer_,12,{1});
    menuLanguageFont.attach(renderer_,1);
  }
  bool open() {
    display_.begin();
    renderer_.setOrientation(GfxRenderer::LandscapeCounterClockwise);
    renderer_.begin();
    books::applyThemePalette(display_);
    books::UiText::instance().setThemeFace(books::uiTextFace());
    renderer_.insertFont(1,EpdFontFamily(12,&font_));
    // All scripts in EPUB filenames use the same SD font fallback machinery.
    loadShelfFonts();
    if(!decompressor_.init())return false;
    fontCache_.setFontDecompressor(&decompressor_);
    renderer_.setFontCacheManager(&fontCache_);
    return true;
  }
  size_t selected() const {
    const size_t first=folderRows();
    return browsing_ && selected_>=first && selected_-first<visible_.size()?
        visible_[selected_-first]:current_;
  }
  bool flowActive() const {
    return selected_<visible_.size() && libraryView_==LibraryView::CoverFlow && browsing_ && !onlineMode_ && !searchEditing_ && !jumpOpen_ &&
        libraryMenu_==LibraryMenu::None && folderRows()==0 && !visible_.empty();
  }
  bool gridActive() const {
    return libraryView_==LibraryView::Grid && browsing_ && !onlineMode_ && !searchEditing_ &&
        !jumpOpen_ && libraryMenu_==LibraryMenu::None;
  }
  bool hasBrowsed() const {return browsed_;}
  bool jumpOpen() const {return jumpOpen_;}
  bool hasBookRow() const {
    if(!browsing_)return !books_.empty();
    return selected_>=folderRows() && selected_-folderRows()<visible_.size() &&
        visible_[selected_-folderRows()]<books_.size();
  }
  bool libraryMenuOpen() const {return libraryMenu_!=LibraryMenu::None;}
  bool localInfoOpen() const {return libraryMenu_==LibraryMenu::Info;}
  struct BrowseContext {
    std::string collection,series,query,path;
    bool favorites=false;
    books::ReadingStatusFilter status=books::ReadingStatusFilter::All;
    bool filtered() const {return favorites || !collection.empty() || !series.empty() || !query.empty() || status!=books::ReadingStatusFilter::All;}
  };
  BrowseContext browseContext() const {
    return {collectionFilter_,seriesFilter_,searchQuery_,hasBookRow()?bookPath():std::string(),favoritesFilter_,statusFilter_};
  }
  void restoreBrowseContext(const BrowseContext& context) {
    if(!context.filtered())return;
    favoritesFilter_=context.favorites;
    statusFilter_=context.status;
    collectionFilter_=collections_.groups.count(context.collection)?context.collection:std::string();
    seriesFilter_=context.series;
    searchQuery_=context.query;
    if(!seriesFilter_.empty()) {
      for(size_t i=0;i<books_.size();++i) {
        if(books_[i].path!=context.path)continue;
        books::ShelfBookInfo info;
        if(books::loadShelfBookInfo(context.path,info))cacheSeries(i,info);
        break;
      }
    }
    refreshVisible();
    selectVisiblePath(context.path);
    browsed_=true; // do not refocus the guide on the next Browse action
    flowPosition_=static_cast<float>(selected_);
  }

  bool scanningSeries() const {return seriesScan_<books_.size() && (libraryMenu_==LibraryMenu::Series || !seriesFilter_.empty());}
  bool seriesIndexed(size_t index) const {return seriesChecked_[index];}
  bool libraryInputBusy() const {
    return activityOpen() || receiving() || (libraryMenu_!=LibraryMenu::None && libraryMenu_!=LibraryMenu::Series);
  }
  bool cacheSeries(size_t index,const books::ShelfBookInfo& info) {
    if(index>=books_.size() || seriesChecked_[index])return false;
    seriesChecked_[index]=true;++seriesScan_;
    const auto key=books::seriesIdentity(info.series);
    if(key.empty())return libraryMenu_==LibraryMenu::Series && seriesScan_==books_.size();
    const auto result=series_.try_emplace(key);
    auto& group=result.first->second;
    if(result.second) {
      group.label=books::normalizeSeriesName(info.series);
      const auto place=std::lower_bound(seriesRows_.begin(),seriesRows_.end(),result.first,
        [](const auto& a,const auto& b){return a->first<b->first;});
      if(static_cast<size_t>(place-seriesRows_.begin())<=libraryChoice_ && !seriesRows_.empty() &&
         libraryMenu_==LibraryMenu::Series)++libraryChoice_;
      seriesRows_.insert(place,result.first);
    }
    const SeriesVolume volume{static_cast<uint32_t>(index),books::compactSeriesVolume(info.volume)};
    group.volumes.insert(std::lower_bound(group.volumes.begin(),group.volumes.end(),volume,books::seriesVolumeBefore),volume);
    if(seriesFilter_==key) {
      const size_t before=hasBookRow()?selected():books_.size();
      refreshVisible();
      const auto row=std::find(visible_.begin(),visible_.end(),before);
      if(row!=visible_.end())selected_=static_cast<size_t>(row-visible_.begin());
      flowPosition_=static_cast<float>(selected_);
    }
    return libraryMenu_==LibraryMenu::Series || seriesFilter_==key;
  }
  void changeRecent(int direction) {
    if(recentIndices_.empty())return;
    const auto last=static_cast<int>(recentIndices_.size())-1;
    const auto next=static_cast<size_t>(std::clamp(static_cast<int>(recentChoice_)+direction,0,last));
    if(next==recentChoice_)return;
    recentChoice_=next;
    current_=recentIndices_[recentChoice_];
    notice_.clear();
  }
  bool recentInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    if(browsing_ || optionsOpen_ || onlineMode_)return false;
    const bool step=action==A::Previous || action==A::Next;
    if(step && recentFocus_) {
      changeRecent(action==A::Next?1:-1);
      return true;
    }
    if(action==A::Back && recentFocus_) {recentFocus_=false;return true;}
    if(action==A::Confirm && homeSelection_==-1) {
      jumpHold_={};
      if(!recentFocus_) {recentFocus_=true;return true;}
      recentFocus_=false;
      homeSelection_=0;
      return false; // open the currently selected book
    }
    return false;
  }
  bool canJump() const {
    return browsing_ && !onlineMode_ && !searchEditing_ && !jumpOpen_ && rowCount()>1;
  }
  bool enterJump() {
    if(!canJump())return false;
    // Build the destinations once from the visible shelf, in its current
    // order. Wheel and touch input use only the resulting bounded groups.
    std::array<size_t,books::alphabet::groupCount> first;
    first.fill(rowCount());
    const size_t folders=folderRows();
    const auto add=[&](size_t group,size_t row) {first[group]=std::min(first[group],row);};
    for(size_t row=0;row<folders;++row)
      add(books::alphabet::titleGroup(folders_[row]),row);
    for(size_t i=0;i<visible_.size();++i) {
      const auto index=visible_[i];
      if(index<books_.size())add(alphabetGroups_[index],folders+i);
    }

    size_t current=first.size();
    if(selected_<folders)current=books::alphabet::titleGroup(folders_[selected_]);
    else if(const size_t index=selected();index<books_.size())current=alphabetGroups_[index];
    jumpSelection_=0;
    jumpGroups_.clear();
    for(size_t group=0;group<first.size();++group) {
      if(first[group]==rowCount())continue;
      if(current==group)jumpSelection_=jumpGroups_.size();
      jumpGroups_.push_back({books::alphabet::label(group),first[group]});
    }
    jumpOpen_=!jumpGroups_.empty();
    flowMoving_=false;flowTouch_=false;gridTouchX_=-1;notice_.clear();
    return jumpOpen_;
  }
  void closeJump() {jumpOpen_=false;}
  void applyJump() {
    selected_=jumpGroups_[jumpSelection_].row;
    flowPosition_=float(selected_);
    closeJump();
  }
  bool jumpInput(books::LogicalAction action,const books::PhysicalEvent& event,size_t steps=1) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    if(action==A::Back || (event.kind==K::TouchUp && event.y<headH())) {
      closeJump();return true;
    }
    if(action==A::Confirm) {applyJump();return true;}
    if(action==A::Next || action==A::Previous) {
      const size_t before=jumpSelection_;
      if(action==A::Next)jumpSelection_+=std::min(steps,jumpGroups_.size()-jumpSelection_-1);
      else jumpSelection_-=std::min(steps,jumpSelection_);
      return before!=jumpSelection_;
    }
    if(event.kind!=K::TouchUp)return false;
    const size_t start=jumpSelection_/JUMP_PAGE*JUMP_PAGE;
    if(event.y>=269 && event.y<303) {
      if(event.x>=30 && event.x<115 && start>=JUMP_PAGE)jumpSelection_=start-JUMP_PAGE;
      else if(event.x>=260 && event.x<345 && start+JUMP_PAGE<jumpGroups_.size())
        jumpSelection_=start+JUMP_PAGE;
      else return false;
      return true;
    }
    if(event.x<JUMP_X || event.x>=JUMP_X+int(JUMP_COLS)*JUMP_W ||
       event.y<JUMP_Y-lift() || event.y>=JUMP_Y-lift()+int(JUMP_ROWS)*JUMP_H)return false;
    const size_t index=start+(event.y-JUMP_Y+lift())/JUMP_H*JUMP_COLS+(event.x-JUMP_X)/JUMP_W;
    if(index>=jumpGroups_.size())return false;
    jumpSelection_=index;
    applyJump();return true;
  }
  bool jumpShortcut(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    if(!browsing_) {jumpHold_={};return false;}
    if(event.kind==K::KeyDown && event.value==218 && jumpHold_==ReaderClock::time_point{})
      jumpHold_=ReaderClock::now();
    if(action==A::Next || action==A::Previous || action==A::Back)jumpHold_={};
    if(action==A::Confirm || event.kind==K::KeyUp || event.kind==K::TouchDown) {
      const auto started=jumpHold_;
      const bool held=action==A::Confirm && jumpHold_!=ReaderClock::time_point{} &&
          ReaderClock::now()-jumpHold_>=std::chrono::milliseconds(550);
      jumpHold_={};
      if(!browsing_ && action==A::Confirm)recentFocus_=false;
      if(held && browsing_ && ReaderClock::now()-started>=std::chrono::milliseconds(1100)) {
        if(hasBookRow())showLocalInfo();
        else openLibraryMenu(LibraryMenu::Tools);
        return true;
      }
      if(held)return enterJump();
    }
    return false;
  }
  bool optionsChosen() const {return !browsing_ && !optionsOpen_ && homeSelection_==2;}
  bool optionsOpen() const {return optionsOpen_;}
  void enterOptions() {
    homeSelection_=2;
    recentFocus_=false;
    optionsOpen_=true;
    optionSelection_=0;
    notice_.clear();
  }
  void closeOptions() {optionsOpen_=false;notice_.clear();}
  bool sortChosen() const {return optionsOpen_ && optionSelection_==OptionSort;}
  bool viewChosen() const {return optionsOpen_ && optionSelection_==OptionView;}
  bool flowSettingsChosen() const {return optionsOpen_ && optionSelection_==OptionFlow;}
  bool fontsChosen() const {return optionsOpen_ && optionSelection_==OptionFonts;}
  bool activityChosen() const {return optionsOpen_ && optionSelection_>=OptionStatistics;}
  bool activityOpen() const {return activityScreen_!=ActivityScreen::None;}
  void enterActivity() {
    activityStats_=std::make_unique<books::ReadingStatistics>();
    readingGoals_=books::ReadingGoals::load();
    activityScreen_=optionSelection_==OptionStatistics?ActivityScreen::Statistics:ActivityScreen::Goals;
    activityRow_=activityScreen_==ActivityScreen::Statistics?3:0;
    notice_.clear();
  }
  void activityInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    using Action=books::LogicalAction;
    const bool touch=event.kind==books::PhysicalKind::TouchUp;
    if(action==Action::Back || (touch && event.y<topY())) {
      notice_.clear();
      if(activityScreen_==ActivityScreen::ByBook) {
        activityScreen_=ActivityScreen::Statistics;
        activityBooks_.clear();activityRow_=3;
      } else {
        activityBooks_.clear();activityStats_.reset();activityScreen_=ActivityScreen::None;
      }
      present();
      return;
    }
    const bool turn=action==Action::Next || action==Action::Previous;
    if(activityScreen_==ActivityScreen::ByBook) {
      if(touch && event.y>=footY() && activityBooks_.size()>visibleRows()) {
        const auto next=(activityRow_/visibleRows()+1)*visibleRows();
        activityRow_=next<activityBooks_.size()?next:0;
        present();return;
      }
      if(!turn || activityBooks_.empty())return;
      if(action==Action::Next && activityRow_+1<activityBooks_.size())++activityRow_;
      if(action==Action::Previous && activityRow_>0)--activityRow_;
      present();
      return;
    }
    const int row=touch && event.x>=12 && event.x<362 &&
        event.y>=topY() && event.y<footY()?(event.y-topY())/rowH():-1;
    if(activityScreen_==ActivityScreen::Statistics) {
      if(action!=Action::Confirm && row!=3)return;
      for(const auto& entry:activityStats_->books())activityBooks_.push_back(&entry.second);
      std::stable_sort(activityBooks_.begin(),activityBooks_.end(),
          [](const auto* a,const auto* b) {
            return a->totals.seconds!=b->totals.seconds?a->totals.seconds>b->totals.seconds:
                a->title<b->title;
          });
      activityScreen_=ActivityScreen::ByBook;
      activityRow_=0;present();return;
    }
    if(turn) {
      activityRow_=action==Action::Next?1:0;
      present();return;
    }
    if(row>=2 || (row<0 && action!=Action::Confirm))return;
    if(row>=0)activityRow_=static_cast<size_t>(row);
    constexpr std::array<unsigned,10> targets{0,5,10,15,20,30,45,60,90,120};
    auto next=readingGoals_;
    auto& target=activityRow_==0?next.minutes:next.pages;
    const auto at=std::upper_bound(targets.begin(),targets.end(),target);
    target=at==targets.end()?targets.front():*at;
    if(next.save()) {readingGoals_=next;notice_.clear();}
    else notice_=books::tr("Could not save goal");
    present();
  }
  bool flowSettingsOpen() const {return flowSettings_;}
  void enterFlowSettings() {
    flowSettings_=true;flowSetting_=0;notice_.clear();
    const size_t folders=folderRows();
    flowPreview_=std::min(selected_>folders?selected_-folders:0,visible_.empty()?0:visible_.size()-1);
    flowPosition_=float(flowPreview_);flowMoving_=flowTouch_=false;
  }
  static int flowSettingRows() {
    return std::max(1,(HalDisplay::DISPLAY_HEIGHT-FLOW_SETTINGS_Y)/books::uiMetrics().row);
  }
  int flowSettingFirst() const {return flowSetting_/flowSettingRows()*flowSettingRows();}
  void flowSettingsInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    const bool touch=event.kind==books::PhysicalKind::TouchUp;
    if(action==A::Back || (touch && event.y<barH())) {
      flowSettings_=false;flowMoving_=false;notice_.clear();present();return;
    }
    if(action==A::Next || action==A::Previous) {
      const int next=std::clamp(flowSetting_+(action==A::Next?1:-1),0,FLOW_SETTING_ROWS-1);
      if(next==flowSetting_)return;
      flowSetting_=next;notice_.clear();present();return;
    }
    if(touch) {
      if(event.y<FLOW_SETTINGS_Y) {  // the covers: the next page of settings
        const int next=flowSettingFirst()+flowSettingRows();
        flowSetting_=next<FLOW_SETTING_ROWS?next:0;
        notice_.clear();present();return;
      }
      const int row=flowSettingFirst()+(event.y-FLOW_SETTINGS_Y)/books::uiMetrics().row;
      if(row>=FLOW_SETTING_ROWS || row>=flowSettingFirst()+flowSettingRows())return;
      flowSetting_=row;
    } else if(action!=A::Confirm)return;
    auto next=flowLook_;
    if(flowSetting_<books::FlowLook::Count)next.next(flowSetting_);
    else next={};
    if(!books::saveFlowLook(flowLookFile(),next))notice_="Cannot save setting";
    else {flowLook_=next;notice_.clear();}
    // A new speed shows itself: the covers move over by one.
    if(flowSetting_==books::FlowLook::Speed && flowLook_.settle()>0) {
      flowPosition_=float(flowPreview_)+1.f;flowMoving_=true;flowAt_=ReaderClock::now();
    } else {flowPosition_=float(flowPreview_);flowMoving_=false;}
    present();
  }
  bool fontManager() const {return fontManager_;}
  void enterFontManager() {
    fontManager_=true;fontRemoveArmed_=false;fontSelection_=0;notice_.clear();
  }
  void fontManagerInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    const bool touch=event.kind==books::PhysicalKind::TouchUp;
    if(action==books::LogicalAction::Back || (touch && event.y<headH())) {
      if(fontRemoveArmed_)fontRemoveArmed_=false;
      else fontManager_=false;
      notice_.clear();present();return;
    }
    if(action==books::LogicalAction::Next || action==books::LogicalAction::Previous) {
      if(action==books::LogicalAction::Next && fontSelection_+1<books::fontPackCount)
        ++fontSelection_;
      else if(action==books::LogicalAction::Previous && fontSelection_>0)--fontSelection_;
      fontRemoveArmed_=false;notice_.clear();present();return;
    }
    bool activate=action==books::LogicalAction::Confirm;
    if(touch && event.y>=topY() && event.y<footY()) {
      const size_t index=(fontSelection_/visibleRows())*visibleRows()+
          static_cast<size_t>((event.y-topY())/rowH());
      if(index>=books::fontPackCount)return;
      if(index!=fontSelection_)fontRemoveArmed_=false;
      fontSelection_=index;activate=true;
    }
    if(!activate)return;
    const auto& pack=books::fontPacks[fontSelection_];
    const bool isLanguageFont=books::menuLanguageFontPack(books::readSystemLanguage())==&pack;
    if(books::fontPackHasFiles(pack)) {
      if(!fontRemoveArmed_) {
        fontRemoveArmed_=true;
        notice_="Confirm remove font";present();return;
      }
      fontRemoveArmed_=false;
      // Release open script fonts before deleting their SD files.
      scriptFonts_.clear(renderer_);
      if(isLanguageFont)menuLanguageFont.detach(renderer_);
      const bool removed=books::removeFontPack(pack);
      if(isLanguageFont)books::setUiEnglishFallback(!menuLanguageFont.load(pack));
      loadShelfFonts();
      notice_=removed?"Font removed":"Font removal failed";
      present();return;
    }
    notice_="Downloading font...";present();
    std::string error;
    const bool installed=books::downloadFontPack(pack,error);
    if(interrupted)return;
    if(installed) {
      if(isLanguageFont)books::setUiEnglishFallback(!menuLanguageFont.load(pack));
      // New script fallbacks are immediately usable by the shelf; the next
      // reader opens its own fonts from disk, including existing saved faces.
      loadShelfFonts();
      notice_="Font installed";
    } else {
      notice_="Font download failed";
      std::fprintf(stderr,"Books font pack %s: %s\n",pack.slug,error.c_str());
    }
    present();
  }
  void toggleView() {
    const auto previous=libraryView_;
    libraryView_=libraryView_==LibraryView::CoverFlow?LibraryView::List:
        libraryView_==LibraryView::List?LibraryView::Grid:LibraryView::CoverFlow;
    if(!saveLibraryView()) {libraryView_=previous;notice_="Cannot save setting";}
    flowMoving_=false;flowPosition_=float(selected_);
  }
  bool gridTouchEvent(const books::PhysicalEvent& event) {
    using K=books::PhysicalKind;
    if(!gridActive()) {gridTouchX_=-1;return false;}
    if(event.kind==K::TouchDown) {
      gridTouchX_=books::grid::hit(event.x,event.y)>=0?event.x:-1;
      gridTouchY_=event.y;
      return gridTouchX_>=0;
    }
    if(gridTouchX_<0)return false;
    if(event.kind==K::TouchMove)return true;
    if(event.kind!=K::TouchUp) {gridTouchX_=-1;return false;}
    const int dx=event.x-gridTouchX_,dy=event.y-gridTouchY_;
    gridTouchX_=-1;
    if(std::abs(dy)>=25 && std::abs(dy)>std::abs(dx)) {
      constexpr size_t count=books::grid::pageSize;
      const size_t start=books::grid::pageStart(selected_);
      if(dy<0 && start+count<rowCount())selected_=std::min(selected_+count,rowCount()-1);
      if(dy>0 && start>=count)selected_-=count;
      notice_.clear();
      present();
      return true;
    }
    return std::abs(dx)>=25 || std::abs(dy)>=25;
  }
  bool animating() const {return (flowActive()||flowSettings_)&&flowMoving_&&!flowTouch_;}
  bool flowTouchEvent(const books::PhysicalEvent& event) {
    using K=books::PhysicalKind;
    if(!flowActive()) {flowTouch_=false;return false;}
    if(event.kind==K::TouchDown && event.y>=books::flow::top && event.y<books::flow::bottom) {
      flowTouch_=true;flowDragged_=false;flowTouchX_=event.x;flowTouchY_=event.y;
      flowTouchStart_=flowMoving_?flowPosition_:float(selected_);
      flowMoving_=false;return true;
    }
    if(!flowTouch_)return false;
    if(event.kind!=K::TouchMove && event.kind!=K::TouchUp) {flowTouch_=false;return false;}
    const int dx=event.x-flowTouchX_,dy=event.y-flowTouchY_;
    if(std::abs(dx)>12 && std::abs(dx)>std::abs(dy))flowDragged_=true;
    if(flowDragged_) {
      flowPosition_=std::clamp(flowTouchStart_-float(dx)/90.f,0.f,float(visible_.size()-1));
      selected_=size_t(std::lround(flowPosition_));
      if(event.kind==K::TouchUp) {
        flowTouch_=false;flowMoving_=true;flowAt_=ReaderClock::now();
      }
      present();return true;
    }
    if(event.kind==K::TouchUp) {
      flowTouch_=false;
      if(std::abs(dx)>12 || std::abs(dy)>12 || std::abs(flowPosition_-float(selected_))>.015f) {
        flowMoving_=true;flowAt_=ReaderClock::now();present();return true;
      }
      return false;
    }
    return true;
  }
  bool folderMode() const {
    return statusFilter_==books::ReadingStatusFilter::All && !favoritesFilter_ && collectionFilter_.empty() && seriesFilter_.empty() && sortMode_==books::ShelfSortMode::Folders && searchQuery_.empty() && !root_.empty();
  }
  size_t folderRows() const {return folderMode()?folders_.size():0;}
  size_t rowCount() const {return folderRows()+visible_.size();}
  bool folderSelected() const {return browsing_ && !searchEditing_ && selected_<folderRows();}
  void openSelectedFolder() {
    if(!folderSelected())return;
    folder_=folder_.empty()?folders_[selected_]:folder_+"/"+folders_[selected_];
    selected_=0;refreshVisible();notice_.clear();
  }
  // Back in a folder: its parent, with the folder just left selected.
  bool folderUp() {
    if(!folderMode() || folder_.empty())return false;
    const auto slash=folder_.rfind('/');
    const std::string child=slash==std::string::npos?folder_:folder_.substr(slash+1);
    folder_=books::shelfParentFolder(folder_);
    refreshVisible();
    const auto it=std::find(folders_.begin(),folders_.end(),child);
    selected_=it==folders_.end()?0:static_cast<size_t>(it-folders_.begin());
    notice_.clear();
    return true;
  }
  bool empty() const {return books_.empty();}
  bool guideSelected() const {return browsing_ && selected()==books_.size();}
  bool browsing() const {return browsing_;}
  bool browseChosen() const {return !browsing_ && !optionsOpen_ && homeSelection_==1;}
  bool onlineChosen() const {return optionsOpen_ && optionSelection_==OptionOnline;}
  bool onlineMode() const {return onlineMode_;}
  bool searching() const {return browsing_ && searchEditing_;}
  // The server list: no network until a server is opened.
  bool enterOnline() {
    config_=books::loadConnectedConfig();
    onlineFromOptions_=optionsOpen_;optionsOpen_=false;
    onlineMode_=true;browsing_=true;searchEditing_=false;fieldEditing_=false;
    onlineScreen_=OnlineScreen::Servers;serverEditMode_=false;
    onlineEntries_.clear();onlineHistory_.clear();
    serverSelection_=0;
    notice_.clear();
    return true;
  }
  bool detailsOpen() const {return onlineMode_ && detailsOpen_;}
  const books::OpdsEntry& detailsEntry() const {return detailsEntry_;}
  void openDetails(const books::OpdsEntry& entry,const std::string& bookDir) {
    detailsEntry_=entry;
    detailsCover_={};
    struct stat info{};
    const std::string file=books::opdsDestination(bookDir,entry);
    detailsOnCard_=!file.empty() && ::lstat(file.c_str(),&info)==0 && S_ISREG(info.st_mode);
    if(!detailsOnCard_ || !books::loadFlowCover(file,detailsCover_.image))
      (void)books::fetchOpdsCover(entry,server_,detailsCover_);
    detailsLines_=wrapInfo(entry.summary.empty()?books::tr("No description"):entry.summary,DETAILS_W,infoPx());
    if(detailsLines_.size()>200)detailsLines_.resize(200);
    detailsScroll_=0;detailsOpen_=true;notice_.clear();
  }
  void closeDetails() {detailsOpen_=false;notice_.clear();}
  int smallWidth(const std::string& text) const {
    int width=0;
    const auto* p=reinterpret_cast<const unsigned char*>(text.c_str());
    while(*p) {
      const uint32_t cp=utf8NextCodepoint(&p);
      int32_t advance=0;int top=0;
      if(renderer_.getCodepointMetrics(1,cp,EpdFontFamily::REGULAR,advance,top))
        width+=fp4::toPixel(advance*150/256);
    }
    return width;
  }
  // Words to lines of at most |width| pixels in the small (150/256) face; a
  // word wider than a line is cut at a whole character.
  std::vector<std::string> wrapSmall(const std::string& text,int width) const {
    std::vector<std::string> lines;
    std::string line;
    size_t i=0;
    while(i<text.size()) {
      size_t end=text.find(' ',i);
      if(end==std::string::npos)end=text.size();
      std::string word=text.substr(i,end-i);
      i=end+1;
      if(word.empty())continue;
      const std::string joined=line.empty()?word:line+" "+word;
      if(smallWidth(joined)<=width){line=joined;continue;}
      if(!line.empty())lines.push_back(line);
      line.clear();
      while(smallWidth(word)>width) {  // a long URL or an unspaced script
        size_t cut=word.size();
        while(cut>1 && smallWidth(word.substr(0,cut))>width) {
          --cut;
          while(cut>0 && (static_cast<unsigned char>(word[cut])&0xC0)==0x80)--cut;
        }
        if(cut==0)cut=1;
        lines.push_back(word.substr(0,cut));
        word.erase(0,cut);
      }
      line=word;
    }
    if(!line.empty())lines.push_back(line);
    return lines;
  }
  bool serverScreen() const {
    return onlineMode_ && !searchEditing_ && onlineScreen_!=OnlineScreen::Catalog;
  }
  bool fieldEditing() const {return onlineMode_ && fieldEditing_ && searchEditing_;}
  const books::OpdsServer& server() const {return server_;}
  // Rows of the server list: the servers, then Add (and Edit, when any).
  // After them, for any library app: receiving books and progress sync.
  size_t serverRows() const {
    if(serverEditMode_)return config_.servers.size()+1;  // + Cancel
    return receiveRow()+2;
  }
  size_t receiveRow() const {return config_.servers.size()+1+(config_.servers.empty()?0:1);}
  bool serverForm() const {return onlineScreen_==OnlineScreen::Form || onlineScreen_==OnlineScreen::Sync;}
  size_t formRows() const {return onlineScreen_==OnlineScreen::Sync?5:formIndex_<0?5:6;}
  enum class ServerAction {None, Redraw, Open, SignIn, Receive, Received};
  // "Receive books": the receiver runs exactly as long as its screen is open.
  bool receiving() const {return receiver_!=nullptr;}
  void openReceiver() {
    receiver_=std::make_unique<books::BookReceiver>(root_,[root=root_]{return books::readingListCsv(root);});
    std::string error;
    if(!receiver_->start(error)) {receiver_.reset();notice_=error;return;}
    receiverAddress_=books::localNetworkAddress();
    receiverVersion_=receiver_->version();
    receiverOpened_=ReaderClock::now();receiverCheck_=receiverOpened_;
    onlineScreen_=OnlineScreen::Receive;
    notice_.clear();
  }
  // Closes it; the last book it saved, "" for none. |look|: books may have
  // come in through Q2 Pod's own page meanwhile.
  std::string closeReceiver(bool* look=nullptr) {
    std::string last;
    if(receiver_) {
      receiver_->stop();last=receiver_->status().lastPath;
      if(look)*look=receiver_->koonaElsewhere();
      receiver_.reset();
    }
    onlineScreen_=OnlineScreen::Servers;
    return last;
  }
  // Every idle wake: shows what came in, and an address that changed.
  void receiverTick() {
    if(!receiver_)return;
    const auto now=ReaderClock::now();
    bool changed=receiver_->version()!=receiverVersion_;
    receiverVersion_=receiver_->version();
    if(now>=receiverCheck_) {
      receiverCheck_=now+std::chrono::seconds(3);
      const auto address=books::localNetworkAddress();
      changed=changed || address!=receiverAddress_;
      receiverAddress_=address;
      // Q2 Pod ends a full-screen app after two minutes without input, unless
      // its "in use" file is fresh. In use here: open for less than ten
      // minutes, or a request in the last ten.
      if(now-std::max(receiverOpened_,receiver_->status().lastRequest)<std::chrono::minutes(10))
        markInUse();
    }
    if(changed)present();
  }
  static void markInUse() {
    const int fd=::open("/tmp/q2-addon.seen",O_WRONLY|O_CREAT|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC,0666);
    if(fd<0)return;
    (void)::fchmod(fd,0666);  // any app's
    (void)::futimens(fd,nullptr);
    ::close(fd);
  }
  // Wheel, Centre, Back and touch on the server list and the server form.
  ServerAction serverInput(books::LogicalAction action,int touchX,int touchY,bool touch) {
    using A=books::LogicalAction;
    if(onlineScreen_==OnlineScreen::Receive)
      return action==A::Back || (touch && touchY<headH())?ServerAction::Received:ServerAction::None;
    const bool form=serverForm();
    size_t& pick=form?formSelection_:serverSelection_;
    const size_t rows=form?formRows():serverRows();
    if(action==A::Back || (touch && touchY<headH())) {
      notice_.clear();
      if(form)onlineScreen_=OnlineScreen::Servers;
      else if(serverEditMode_){serverEditMode_=false;serverSelection_=0;}
      else {
        const bool returnToOptions=onlineFromOptions_;
        goHome();
        if(returnToOptions) {enterOptions();optionSelection_=OptionOnline;}
      }
      return ServerAction::Redraw;
    }
    if(action==A::Next || action==A::Previous) {
      const size_t before=pick;
      if(action==A::Next && pick+1<rows)++pick;
      if(action==A::Previous && pick>0)--pick;
      if(pick!=before){notice_.clear();if(form)formDeleteArmed_=false;}
      return pick!=before?ServerAction::Redraw:ServerAction::None;
    }
    if(touch) {
      if(touchY<topY())return ServerAction::None;
      const size_t start=(pick/visibleRows())*visibleRows();
      const size_t row=static_cast<size_t>((touchY-topY())/rowH());
      if(row>=visibleRows() || start+row>=rows)return ServerAction::None;
      if(form && pick!=start+row)formDeleteArmed_=false;
      pick=start+row;
    } else if(action!=A::Confirm)return ServerAction::None;
    notice_.clear();
    if(form)return formChoice();
    const size_t count=config_.servers.size();
    if(serverEditMode_) {
      if(pick>=count){serverEditMode_=false;serverSelection_=0;return ServerAction::Redraw;}
      openForm(static_cast<int>(pick));return ServerAction::Redraw;
    }
    if(pick<count){server_=config_.servers[pick];return ServerAction::Open;}
    if(pick==count) {
      if(count>=books::kMaxOpdsServers){notice_="Up to 8 servers";return ServerAction::Redraw;}
      openForm(-1);return ServerAction::Redraw;
    }
    if(pick==receiveRow())return ServerAction::Receive;
    if(pick==receiveRow()+1) {openSyncForm();return ServerAction::Redraw;}
    serverEditMode_=true;serverSelection_=0;
    return ServerAction::Redraw;
  }
  // Progress sync: the account in connected.conf, in the servers' form.
  void openSyncForm() {
    config_=books::loadConnectedConfig();
    form_={{},config_.syncUrl,config_.username,config_.password};
    syncEnabled_=config_.enableSync || config_.syncUrl.empty();  // on, when it is set up here
    formSelection_=0;formDeleteArmed_=false;
    onlineScreen_=OnlineScreen::Sync;
  }
  // Which of formField's fields a form row edits.
  size_t formFieldOf(size_t row) const {
    return onlineScreen_==OnlineScreen::Sync?(row<3?row+1:4):row;
  }
  bool saveSyncForm() {
    form_.url=books::withHttpScheme(form_.url);
    auto saved=books::loadConnectedConfig();
    saved.syncUrl=form_.url;saved.username=form_.username;saved.password=form_.password;
    saved.enableSync=syncEnabled_;
    if(syncEnabled_ && !books::parseHttpUrl(form_.url).valid) {notice_="Type the server URL";return false;}
    if(syncEnabled_ && !saved.syncConfigured()) {notice_="Type user and password";return false;}
    std::string error;
    if(!books::saveConnectedConfig(saved,error)) {notice_=error;return false;}
    config_=books::loadConnectedConfig();
    return true;
  }
  // The saved account tried at the server; the form stays, with the answer.
  void checkSyncAccount() {
    std::string error;
    notice_=books::checkKoreaderAccount(config_,error)?"Saved. Signed in":error;
  }
  void openForm(int index) {
    formIndex_=index;
    form_=index<0?books::OpdsServer{}:config_.servers[static_cast<size_t>(index)];
    formSelection_=index<0?1:0;  // a new server starts at its URL
    formDeleteArmed_=false;
    onlineScreen_=OnlineScreen::Form;
  }
  std::string* formField(size_t row) {
    switch(row) {
      case 0: return &form_.name;
      case 1: return &form_.url;
      case 2: return &form_.username;
      case 3: return &form_.password;
      default: return nullptr;
    }
  }
  ServerAction formChoice() {
    if(std::string* field=formField(formFieldOf(formSelection_))) {
      fieldIndex_=formFieldOf(formSelection_);
      searchQuery_=*field;
      fieldEditing_=true;searchEditing_=true;onlineSearching_=false;
      keypad_.reset();
      keypad_.setUrlMode(fieldIndex_!=0);
      searchKey_=books::T9Keypad::Abc;
      return ServerAction::Redraw;
    }
    if(onlineScreen_==OnlineScreen::Sync) {
      if(formSelection_==3) {syncEnabled_=!syncEnabled_;return ServerAction::Redraw;}
      if(!saveSyncForm())return ServerAction::Redraw;
      if(syncEnabled_)return ServerAction::SignIn;
      notice_="Saved. Sync is off";
      return ServerAction::Redraw;
    }
    auto saved=books::loadConnectedConfig();  // keep the sync settings as they are now
    saved.servers=config_.servers;
    if(formSelection_==4) {  // Save
      form_.url=books::withHttpScheme(form_.url);
      if(auto problem=books::opdsServerProblem(form_);!problem.empty()) {
        notice_=problem;return ServerAction::Redraw;
      }
      if(formIndex_<0)saved.servers.push_back(form_);
      else saved.servers[static_cast<size_t>(formIndex_)]=form_;
    } else {  // Delete, on a second press
      if(!formDeleteArmed_){formDeleteArmed_=true;return ServerAction::Redraw;}
      saved.servers.erase(saved.servers.begin()+formIndex_);
    }
    std::string error;
    if(!books::saveConnectedConfig(saved,error)){notice_=error;return ServerAction::Redraw;}
    const bool removed=formSelection_==5;
    config_=books::loadConnectedConfig();
    onlineScreen_=OnlineScreen::Servers;serverEditMode_=false;
    serverSelection_=removed||config_.servers.empty()?0:
        formIndex_<0?config_.servers.size()-1:static_cast<size_t>(formIndex_);
    notice_=removed?"Server deleted":"Server saved";
    return ServerAction::Redraw;
  }
  // "Offline: 22 Nov 13:05": the page is the copy kept on the card.
  static std::string offlineNotice(long long savedAt) {
    char when[32]="";
    const std::time_t t=static_cast<std::time_t>(savedAt);
    std::tm local{};
    if(savedAt>0 && localtime_r(&t,&local))std::strftime(when,sizeof(when)," %d/%m %H:%M",&local);
    return std::string(books::tr("Offline copy"))+when;
  }
  // Opens server_'s catalog; on failure the server list stays, with why.
  bool openServer() {
    onlineHistory_.clear();
    std::string url=server_.url;
    auto feed=books::findOpdsFeed(url,server_);
    if(feed.error.empty() && url!=server_.url) {
      // The feed was found from the server's web page: open it directly next time.
      auto saved=books::loadConnectedConfig();
      for(auto& server:saved.servers)
        if(server.url==server_.url && server.username==server_.username)server.url=url;
      std::string error;
      if(books::saveConnectedConfig(saved,error))config_=books::loadConnectedConfig();
      server_.url=url;
    }
    return openOnlinePage(url,std::move(feed),false);
  }
  bool loadOnlinePage(const std::string& url,bool saveHistory) {
    return openOnlinePage(url,books::fetchOpdsFeed(url,server_),saveHistory);
  }
  bool openOnlinePage(const std::string& url,books::OpdsFeed feed,bool saveHistory) {
    if(!feed.error.empty()) {
      notice_=feed.error;
      return false;
    }
    if(saveHistory && onlineHistory_.size()<12)
      onlineHistory_.push_back(onlineUrl_);
    onlineUrl_=url;
    const bool offline=feed.offline;
    const long long savedAt=feed.savedAt;
    showFeed(std::move(feed));
    onlineScreen_=OnlineScreen::Catalog;
    onlineMode_=true;
    browsing_=true;
    searchEditing_=false;
    notice_.clear();
    if(offline)notice_=offlineNotice(savedAt);
    return true;
  }
  void returnFromOnline() {
    if(onlineHistory_.empty()) {  // the catalog's first page: back to the servers
      onlineEntries_.clear();onlineScreen_=OnlineScreen::Servers;notice_.clear();return;
    }
    const auto previous=onlineHistory_.back();
    onlineHistory_.pop_back();
    // A failed network fetch must not strand the user: back to the servers.
    auto feed=books::fetchOpdsFeed(previous,server_);
    if(!feed.error.empty()) {
      onlineEntries_.clear();onlineHistory_.clear();
      onlineScreen_=OnlineScreen::Servers;notice_=feed.error;return;
    }
    onlineUrl_=previous;
    const bool offline=feed.offline;
    const long long savedAt=feed.savedAt;
    showFeed(std::move(feed));
    notice_=offline?offlineNotice(savedAt):std::string();
  }
  // M4: a feed's search link becomes a first "Search" row and its rel="next"
  // link a last "More results" row (OPDS catalogs page long lists).
  void showFeed(books::OpdsFeed feed) {
    onlineTitle_=feed.title.empty()?"Connected library":feed.title;
    onlineEntries_=std::move(feed.entries);
    feed.entries.clear();
    if(!feed.searchTemplate.empty() || !feed.searchDescription.empty()) {
      books::OpdsEntry search;
      search.kind=books::OpdsEntry::Kind::Search;
      search.title="Search this catalog";
      onlineEntries_.insert(onlineEntries_.begin(),std::move(search));
    }
    if(!feed.nextHref.empty()) {
      books::OpdsEntry more;
      more.kind=books::OpdsEntry::Kind::More;
      more.title="More results";
      more.href=feed.nextHref;
      onlineEntries_.push_back(std::move(more));
    }
    onlineFeed_=std::move(feed);
    onlineSelection_=0;
    onlineSearching_=false;searchEditing_=false;
  }
  void enterOnlineSearch() {
    onlineSearching_=true;searchEditing_=true;searchKey_=books::T9Keypad::Abc;searchQuery_.clear();
    keypad_.reset();
    notice_.clear();
  }
  bool onlineSearching() const {return onlineMode_ && onlineSearching_ && searchEditing_;}
  // DONE on the catalog keyboard asks for the search (applySearchChoice).
  bool takeSearchSubmit() {const bool r=searchSubmit_;searchSubmit_=false;return r;}
  // Run the typed query against the catalog; the results page is pushed on
  // the history, so Back returns to the page that was searched.
  bool submitOnlineSearch() {
    std::string error;
    const std::string url=books::opdsSearchUrl(onlineFeed_,searchQuery_,error,server_);
    if(url.empty()) {
      notice_=searchQuery_.empty()?"Type a search first":error;
      return false;
    }
    if(!loadOnlinePage(url,true))return false;  // showFeed closes the keyboard
    if(onlineEntries_.empty())notice_="No results";
    return true;
  }
  bool onlineHasSelection() const {return onlineSelection_<onlineEntries_.size();}
  books::OpdsEntry onlineEntry() const {
    return onlineHasSelection()?onlineEntries_[onlineSelection_]:
      books::OpdsEntry{};
  }
  void onlineTouch(int x,int y) {
    if(y<topY() || y>=footY())return;
    const size_t start=(onlineSelection_/visibleRows())*visibleRows();
    const size_t selected=start+static_cast<size_t>((y-topY())/rowH());
    if(selected<onlineEntries_.size())onlineSelection_=selected;
  }
  void enterBrowser(bool focusGuide=false) {
    browsing_=true;searchEditing_=false;notice_.clear();
    if(!browsed_ && folderMode() && current_<books_.size()) {  // open the current book's folder, on it
      std::string where;
      folder_=books::shelfRelativeFolder(root_,books_[current_].path,where)?where:std::string();
      refreshVisible();
      const auto it=std::find(visible_.begin(),visible_.end(),current_);
      selected_=it==visible_.end()?0:folderRows()+static_cast<size_t>(it-visible_.begin());
    }
    if(focusGuide && statusFilter_==books::ReadingStatusFilter::All)selected_=folderRows();
    browsed_=true;
  }
  void goHome() {
    if(receiver_)(void)closeReceiver();
    browsing_=false;onlineMode_=false;onlineFromOptions_=false;searchEditing_=false;optionsOpen_=false;
    homeSelection_=books_.empty()?1:0;
    recentFocus_=false;
    fieldEditing_=false;serverEditMode_=false;onlineScreen_=OnlineScreen::Servers;
    detailsOpen_=false;
    keypad_.setUrlMode(false);
    if(!searchQuery_.empty()) {
      const size_t index=selected_<visible_.size()?visible_[selected_]:books_.size();
      searchQuery_.clear();
      if(folderMode() && index<books_.size()) {
        (void)books::shelfRelativeFolder(root_,books_[index].path,folder_);
      }
      refreshVisible();
      const auto it=std::find(visible_.begin(),visible_.end(),index);
      selected_=it==visible_.end()?0:folderRows()+static_cast<size_t>(it-visible_.begin());
    }
    gridTouchX_=-1;
    notice_.clear();
  }
  void enterSearch() {
    browsing_=true;searchEditing_=true;searchKey_=books::T9Keypad::Abc;keypad_.reset();
    notice_.clear();
  }
  void endSearch() {
    searchEditing_=false;onlineSearching_=false;fieldEditing_=false;
    keypad_.setUrlMode(false);notice_.clear();
  }
  static constexpr size_t SEARCH_KEY_COUNT=books::kT9Keys;
  // The keypad: rows of 4 keys under the field (Q2's own T9 layout).
  static constexpr int KB_X=12, KB_Y=112, KB_W=86, KB_H=37, KB_GAP=2;
  bool applySearchChoice() {
    const auto result=keypad_.press(static_cast<int>(searchKey_),searchQuery_,
                                    fieldEditing_?(fieldIndex_==1?400:fieldIndex_==0?64:128):
                                    onlineSearching_?40:24);
    if(result==books::T9Result::Done && fieldEditing_) {
      if(std::string* field=formField(fieldIndex_))*field=searchQuery_;
      searchQuery_.clear();endSearch();formDeleteArmed_=false;
      return true;
    }
    if(fieldEditing_)return true;
    if(result==books::T9Result::Done) {
      if(onlineSearching_){searchSubmit_=true;return true;}
      endSearch();return true;
    }
    if(onlineSearching_)return true;  // a catalog query: nothing local to filter
    refreshVisible();
    selected_=0;
    return true;
  }
  // Preserve book identity across list rebuilds, not its numeric row.
  void selectVisiblePath(const std::string& path) {
    if(!path.empty()) {
      for(size_t i=0;i<visible_.size();++i) {
        const auto index=visible_[i];
        if(index<books_.size() && books_[index].path==path) {
          selected_=folderRows()+i;
          flowPosition_=static_cast<float>(selected_);
          return;
        }
      }
    }
    selected_=folderRows()+(visible_.size()>1?1u:0u);
    flowPosition_=static_cast<float>(selected_);
  }
  void refreshVisible() {
    // Capture the old selection using the actual previous folder count;
    // the filter flags may already have changed before rebuilding.
    const size_t oldFolders=folders_.size();
    std::string previousPath;
    const bool wasGuide=selected_>=oldFolders && selected_-oldFolders<visible_.size() &&
        visible_[selected_-oldFolders]==books_.size();
    if(selected_>=oldFolders && selected_-oldFolders<visible_.size()) {
      const auto index=visible_[selected_-oldFolders];
      if(index<books_.size())previousPath=books_[index].path;
    }
    flowMoving_=false;flowTouch_=false;
    visible_.clear();
    visible_.push_back(books_.size());  // Virtual guide, even when the shelf is empty.
    folders_.clear();
    if(folderMode()) {
      auto view=books::shelfFolderView(books_,root_,folder_);
      if(view.folders.empty() && view.books.empty() && !folder_.empty()) {
        folder_.clear();view=books::shelfFolderView(books_,root_,folder_);
      }
      folders_=std::move(view.folders);
      visible_.insert(visible_.end(),view.books.begin(),view.books.end());
      if(selected_>=rowCount())selected_=0;
      return;
    }
    const auto addBook=[&](size_t i) {
      const auto& path=books_[i].path;
      if(favoritesFilter_ && !collections_.favorites.count(path))return;
      if(statusFilter_!=books::ReadingStatusFilter::All && !books::matchesReadingStatus(statusFilter_,bookStatus(i)))return;
      if(!collectionFilter_.empty()) {
        const auto group=collections_.groups.find(collectionFilter_);
        if(group==collections_.groups.end() || !group->second.count(path))return;
      }
      if(searchQuery_.empty()) {visible_.push_back(i);return;}
      const auto& info=details(i);
      if(books::shelfSearchMatches(
          searchQuery_,books_[i].label,info.title,info.author))
        visible_.push_back(i);
    };
    if(seriesFilter_.empty()) {
      for(size_t i=0;i<books_.size();++i)addBook(i);
    } else {
      const auto group=series_.find(seriesFilter_);
      if(group!=series_.end())for(const auto& volume:group->second.volumes)addBook(volume.index);
    }
    if(wasGuide) {selected_=0;flowPosition_=0;}
    else selectVisiblePath(previousPath);
  }
  const std::string& bookPath() const {return books_[selected()].path;}
  bool change(int direction) {
    notice_.clear();
    if(onlineMode_ && !searchEditing_ && detailsOpen_) {
      const size_t last=detailsLines_.size()>detailsRoom_?detailsLines_.size()-detailsRoom_:0;
      const size_t before=detailsScroll_;
      if(direction>0 && detailsScroll_<last)++detailsScroll_;
      else if(direction<0 && detailsScroll_>0)--detailsScroll_;
      return before!=detailsScroll_;
    }
    if(onlineMode_ && !searchEditing_) {
      if(onlineEntries_.empty())return false;
      const size_t before=onlineSelection_;
      if(direction>0 && onlineSelection_+1<onlineEntries_.size())
        ++onlineSelection_;
      else if(direction<0 && onlineSelection_>0)--onlineSelection_;
      return before!=onlineSelection_;
    }
    if(searchEditing_) {
      const auto before=searchKey_;
      searchKey_=static_cast<size_t>((
        static_cast<int>(searchKey_)+direction+
        static_cast<int>(SEARCH_KEY_COUNT))%static_cast<int>(SEARCH_KEY_COUNT));
      return searchKey_!=before;
    }
    if(optionsOpen_) {
      const int next=std::clamp(optionSelection_+direction,0,OPTION_COUNT-1);
      if(next==optionSelection_)return false;
      optionSelection_=next;
      return true;
    }
    if(!browsing_) {
      const int first=books_.empty()?1:(recentIndices_.size()>1?-1:0);
      const int next=std::clamp(homeSelection_+direction,first,2);
      if(next==homeSelection_)return false;
      homeSelection_=next;
      recentFocus_=false;
      return true;
    }
    if(rowCount()==0)return false;
    const auto before=selected_;
    if(direction>0 && selected_+1<rowCount())++selected_;
    else if(direction<0 && selected_>0)--selected_;
    if(selected_!=before && flowActive()) {
      if(flowLook_.settle()<=0) {flowPosition_=float(selected_);flowMoving_=false;return true;}
      if(!flowMoving_)flowPosition_=float(before);
      if(std::abs(float(selected_)-flowPosition_)>3.f)
        flowPosition_=float(selected_)+(direction>0?-3.f:3.f);
      if(!flowMoving_)flowAt_=ReaderClock::now();
      flowMoving_=true;
      animationTick();
    }
    return selected_!=before;
  }
  bool tap(int x,int y) {
    if(x<0||x>=375)return false;
    if(onlineMode_ && !searchEditing_) {
      if(y<headH()) {returnFromOnline();return true;}
      onlineTouch(x,y);return true;
    }
    if(searchEditing_) {
      if(y>=269){endSearch();return true;}
      if(y<KB_Y||x<KB_X)return false;
      const size_t column=static_cast<size_t>((x-KB_X)/(KB_W+KB_GAP));
      const size_t row=static_cast<size_t>((y-KB_Y)/(KB_H+KB_GAP));
      if(column>=4||row>=4)return false;
      const size_t option=row*4+column;
      searchKey_=option;
      return applySearchChoice();
    }
    if(optionsOpen_) {
      const int visible=static_cast<int>(visibleRows());
      if(y>=footY() && visible<OPTION_COUNT) {
        optionSelection_=optionSelection_<visible?visible:0;
        present();return false;
      }
      if(x<12 || x>=362 || y<topY() || y>=footY())return false;
      const int row=optionSelection_/visible*visible+(y-topY())/rowH();
      if(row>=OPTION_COUNT)return false;
      optionSelection_=row;
      return true;
    }
    if(!browsing_) {
      if(y>=HOME_CARD_TOP-lift() && y<HOME_CARD_BOTTOM-lift() && !books_.empty()) {
        if(x<18 || x>=HOME_CARD_RIGHT)return false;
        if(x>=HOME_NAV_X && recentIndices_.size()>1) {
          homeSelection_=-1;
          recentFocus_=true;
          changeRecent(x<HOME_NAV_MID?-1:1);
          present();
          return false;
        }
        homeSelection_=0;
        recentFocus_=false;
        return true;
      }
      if(x<12 || x>=362 || y<homeTop())return false;
      const int offset=y-homeTop();
      const int row=offset/homeRowStep();
      if(row>2 || offset%homeRowStep()>=homeRowH() || (row==0 && books_.empty()))return false;
      homeSelection_=row;
      recentFocus_=false;
      return true;
    }
    if(y>=barH() && y<headH()) {
      if(x>=libraryX()-10){openLibraryMenu(LibraryMenu::Tools);return true;}
      if(x>=232)return enterJump();
      enterSearch();return true;
    }
    if(flowActive()) {
      if(y<books::flow::top || y>=books::flow::bottom)return false;
      const float position=flowMoving_?flowPosition_:float(selected_);
      size_t picked=visible_.size();
      float nearest=books::flow::reach;
      for(size_t row=size_t(std::max(0,int(std::floor(position-books::flow::reach))));
          row<visible_.size() && float(row)-position<books::flow::reach;++row) {
        const float d=float(row)-position;
        if(std::abs(d)>=nearest)continue;
        if(books::flow::hit(flowCoverAt(row),d,x,y,flowLook_)) {picked=row;nearest=std::abs(d);}
      }
      if(picked==visible_.size())return false;
      if(picked==selected_ && !flowMoving_)return true;
      flowPosition_=position;selected_=picked;
      flowMoving_=true;flowAt_=ReaderClock::now();
      return false;
    }
    if(gridActive()) {
      const int cell=books::grid::hit(x,y);
      if(cell<0)return false;
      const size_t index=books::grid::pageStart(selected_)+static_cast<size_t>(cell);
      if(index>=rowCount())return false;
      const bool activate=index==selected_;
      selected_=index;
      notice_.clear();
      return activate;
    }
    if(rowCount()==0||y<topY()||y>=footY())return false;
    const size_t start=(selected_/visibleRows())*visibleRows();
    const size_t index=start+static_cast<size_t>((y-topY())/rowH());
    if(index>=rowCount())return false;
    selected_=index;
    return true;
  }
  const books::ShelfDetails& details(size_t index) {
    if(!detailsChecked_[index]) {
      detailsChecked_[index]=true;
      (void)books::loadShelfDetails(books_[index].path,cachedDetails_[index]);
    }
    return cachedDetails_[index];
  }
  void drawBookCover(int x,int y,size_t index,int width=books::ShelfCover::width,int height=books::ShelfCover::height) {
    if(displayedCoverIndex_!=index) {
      displayedColorCover_={};
      (void)books::loadFlowCover(books_[index].path,displayedColorCover_);
      displayedCoverIndex_=index;
    }
    if(!books::uiThemed())renderer_.drawRect(x-1,y-1,width+2,height+2,true);
  }
  void markArtworkChecked(size_t index) {artworkChecked_[index]=true;}
  std::optional<size_t> featuredArtwork() const {
    if(browsing_ || optionsOpen_ || onlineMode_ || fontManager_ || books_.empty() ||
       artworkChecked_[current_] ||
       (displayedCoverIndex_==current_ && displayedColorCover_.valid()))return std::nullopt;
    return current_;
  }
  void onIndexedBook(size_t index) {
    for(auto& slot:flowSlots_)if(slot.used && slot.index==index)slot.used=false;
    detailsChecked_[index]=false;
    cachedDetails_[index]={};
    if(index==displayedCoverIndex_)displayedCoverIndex_=size_t(-1);
    if(!searchQuery_.empty() && libraryMenu_==LibraryMenu::None)refreshVisible();
  }
  void setNotice(std::string notice) {notice_=std::move(notice);}
  // Draw compact ASCII interface labels using CrossPoint's existing
  // glyph scaler. Reader/body fonts and multilingual fallbacks are unchanged.
  void drawCompactLabel(int x,int baseline,const char* label,int scale=192,int right=362) {
    // UI labels, translated; UTF-8 so translations keep their accents.
    const std::string text=books::tr(label);
    {
      const int px=std::max(books::uiThemed()?books::uiMetrics().detailPx:13,scale*24/256);
      auto& ui=books::uiFace(px);
      if(ui.available() && ui.drawable(text) &&
         uiDraw(x,baseline-ui.ascent(px),ui.fit(text,px,right-x),px,right))return;
    }
    const auto* p=reinterpret_cast<const unsigned char*>(text.c_str());
    while(*p) {
      const uint32_t cp=utf8NextCodepoint(&p);
      const int slot=menuLanguageFont.glyphSlot(1,cp);
      int32_t advance=0;int top=0;
      if(renderer_.getCodepointMetrics(slot,cp,EpdFontFamily::REGULAR,advance,top) &&
         x+fp4::toPixel(advance*scale/256)>right)break;
      x+=renderer_.drawScaledCodepoint(slot,cp,EpdFontFamily::REGULAR,x,baseline,scale);
    }
  }
  // A list row's second line (an author), in font 1's own glyphs scaled down:
  // two full-size lines of font 1 (34 px apart) cannot share a 38 px row, and
  // drawing the second at +18 px overprinted the next row. Draws nothing and
  // returns false when font 1 lacks a character (CJK comes from a fallback
  // font that scaled drawing does not reach), rather than dropping letters.
  bool drawSmallLine(int x,int baseline,const std::string& text,int maxWidth,int scale=150) {
    int totalWidth=0;
    const auto* probe=reinterpret_cast<const unsigned char*>(text.c_str());
    while(*probe) {
      const uint32_t cp=utf8NextCodepoint(&probe);
      int32_t advance=0;int top=0;
      if(!renderer_.getCodepointMetrics(1,cp,EpdFontFamily::REGULAR,advance,top))return false;
      totalWidth+=fp4::toPixel(advance*scale/256);
    }
    int limit=x+maxWidth;
    if(totalWidth>maxWidth) {
      int32_t advance=0;int top=0;
      if(renderer_.getCodepointMetrics(1,'.',EpdFontFamily::REGULAR,advance,top))
        limit-=3*fp4::toPixel(advance*scale/256);
    }
    const auto* p=reinterpret_cast<const unsigned char*>(text.c_str());
    int cx=x;
    while(*p) {
      const uint32_t cp=utf8NextCodepoint(&p);
      int32_t advance=0;int top=0;
      (void)renderer_.getCodepointMetrics(1,cp,EpdFontFamily::REGULAR,advance,top);
      const int width=fp4::toPixel(advance*scale/256);
      if(cx+width>limit) {  // clip at a whole character, with an ellipsis
        for(int dot=0;dot<3;++dot)
          cx+=renderer_.drawScaledCodepoint(1,'.',EpdFontFamily::REGULAR,cx,baseline,scale);
        break;
      }
      cx+=renderer_.drawScaledCodepoint(1,cp,EpdFontFamily::REGULAR,cx,baseline,scale);
    }
    return true;
  }
  void invertRect(int x0,int y0,int width,int height) {books::paintSelection(display_,x0,y0,width,height);}
  // One book or catalog row: the title in font 1, an author beneath it in a
  // smaller line when there is one (else the title is centred in the row).
  // Clip at a whole character to a pixel width: wide CJK titles clipped by a
  // character count still ran past the row's right edge.
  std::string fitWidth(std::string text,int maxWidth,int uiPx=0) const {
    if(uiPx)return books::uiFace(uiPx).fit(std::move(text),uiPx,maxWidth);
    const auto width=[this](const std::string& value) {return renderer_.getTextWidth(1,value.c_str());};
    if(width(text)<=maxWidth)return text;
    const std::string dots="...";
    while(!text.empty()) {
      size_t cut=text.size()-1;
      while(cut>0 && (static_cast<unsigned char>(text[cut])&0xC0)==0x80)--cut;
      text.erase(cut);
      while(!text.empty() && text.back()==' ')text.pop_back();
      if(width(text+dots)<=maxWidth)return text+dots;
    }
    return dots;
  }
  // Library text in Q2 Pod's TrueType faces (UiText) when they have every
  // character; else font 1 with its script fallbacks, as before.
  static int shelfRowPx() {return books::uiMetrics().rowPx;}
  static int shelfSmallPx() {return books::uiMetrics().detailPx;}
  // A book's name beside its cover.
  static int bookTitlePx() {return !books::uiThemed()?19:books::uiClassic()?23:20;}
  static int infoPx() {return books::uiThemed()?shelfSmallPx():15;}
  static int infoStep() {
    auto& ui=books::uiFace(infoPx());
    return std::max(19,ui.available()?ui.lineHeight(infoPx())+2:19);
  }
  bool uiDraw(int x,int top,const std::string& text,int px,int maxX) {
    auto& ui=books::uiFace(px);
    if(!ui.available() || !ui.drawable(text))return false;
    ui.draw(display_,x,top,text,px,maxX);
    return true;
  }
  // |into|: the row opens a page. A menu's |detail| is its value, on the right.
  void drawListRow(int y,const std::string& rawTitle,const std::string& detail,bool active,bool into=false) {
    const int height=books::uiThemed()?rowH():rowH()-2;
    const int x=books::uiMetrics().textX,right=into && books::uiThemed()?306:352;
    auto& ui=books::UiText::instance();
    const bool drawable=ui.available() && ui.drawable(rawTitle) && (detail.empty() || ui.drawable(detail));
    int detailY=0,detailH=0;
    if(drawable && books::uiThemed() && !tallRows()) {
      const int top=y+(height-ui.lineHeight(shelfRowPx()))/2,width=ui.width(detail,shelfRowPx());
      ui.draw(display_,x,top,ui.fit(rawTitle,shelfRowPx(),right-x-(width?width+12:0)),shelfRowPx(),right);
      ui.draw(display_,right-width,top,detail,shelfRowPx(),right);
      if(!books::uiClassic())books::paintSecond(display_,right-width,y,width,height);
    } else if(drawable) {
      auto& small=books::uiFace(shelfSmallPx());
      const int rowPx=detail.empty() || books::uiThemed()?shelfRowPx():20;
      const int titleH=ui.lineHeight(rowPx);
      detailH=detail.empty()?0:small.lineHeight(shelfSmallPx());
      const int top=y+(height-titleH-detailH)/2;
      detailY=top+titleH;
      ui.draw(display_,x,top,ui.fit(rawTitle,rowPx,right-x),rowPx,right);
      if(detailH) {
        small.draw(display_,x,detailY,small.fit(detail,shelfSmallPx(),right-x),shelfSmallPx(),right);
        books::paintSecond(display_,x,detailY,right-x,detailH);
      }
    } else {
      const std::string title=fitWidth(rawTitle,right-x);
      if(detail.empty())drawRowLabel(x,y,height,title.c_str());
      else {
        const int block=std::max(0,height-45)/2;
        renderer_.drawText(1,x,y+block-3,title.c_str(),true);
        if(!drawSmallLine(x,y+block+41,detail,right-x)) {
          // no glyphs for the author: centre the title alone instead
          renderer_.fillRect(x,y,right-x,height,false);
          drawRowLabel(x,y,height,title.c_str());
        }
      }
    }
    if(into)books::drawChevron(display_,y,height,active);
    if(active)invertRect(12,y,350,height);
    if(active && detailH)books::paintPickQuiet(display_,x,detailY,right-x,detailH);
  }
  // A one-line row with its value on the right, whatever the page's row height.
  void drawSettingRow(int y,int height,const std::string& name,const std::string& value,bool active) {
    const int x=books::uiMetrics().textX,right=340,px=shelfRowPx();
    auto& ui=books::UiText::instance();
    if(ui.available() && ui.drawable(name) && ui.drawable(value)) {
      const int top=y+(height-ui.lineHeight(px))/2,width=value.empty()?0:ui.width(value,px);
      ui.draw(display_,x,top,ui.fit(name,px,right-x-width-(width?12:0)),px,right);
      if(width)ui.draw(display_,right-width,top,value,px,right);
      if(width && !books::uiClassic())books::paintSecond(display_,right-width,y,width,height);
    } else {
      const int width=renderer_.getTextWidth(1,value.c_str());
      drawRowLabel(x,y,height,fitWidth(name,right-x-width-12).c_str());
      if(!value.empty())drawRowLabel(right-width,y,height,value.c_str());
    }
    if(active)invertRect(12,y,350,height);
  }
  void drawRowLabel(int x,int y,int height,const char* label,bool black=true) {
    if(black) {
      auto& ui=books::UiText::instance();
      const std::string text=books::tr(label);
      if(ui.available() && ui.drawable(text) &&
         uiDraw(x,y+(height-ui.lineHeight(shelfRowPx()))/2,text,shelfRowPx(),362))return;
    }
    const int textY=y+(height-renderer_.getLineHeight(1))/2;
    renderer_.drawText(1,x,textY,books::tr(label),black);
  }
  void openLibraryMenu(LibraryMenu menu) {
    libraryMenu_=menu;
    libraryChoice_=0;
    libraryDeleteArmed_=false;
    if(menu!=LibraryMenu::None)notice_.clear();
    flowMoving_=false;flowTouch_=false;gridTouchX_=-1;
  }
  std::vector<std::string> wrapInfo(const std::string& text,int width,int px) const {
    auto& ui=books::uiFace(px);
    return ui.available() && ui.drawable(text)?ui.wrap(text,px,width):wrapSmall(text,width);
  }
  void showLocalInfo() {
    if(!hasBookRow())return;
    localInfoFromTools_=libraryMenu_==LibraryMenu::Tools;
    const auto index=selected();
    localInfo_={};
    const auto result=books::indexShelfBook(books_[index].path,&localInfo_);
    if(result.updated)onIndexedBook(index);
    (void)cacheSeries(index,localInfo_);
    const auto row=std::find(visible_.begin(),visible_.end(),index);
    if(row!=visible_.end())selected_=folderRows()+static_cast<size_t>(row-visible_.begin());
    // A metadata refresh may change search matches. Never show or open a
    // different row if the original selection disappeared.
    if(browsing_ && (row==visible_.end() || !hasBookRow() || selected()!=index)) {
      openLibraryMenu(LibraryMenu::None);return;
    }
    if(localInfo_.title.empty() || localInfo_.author.empty()) {
      const auto& cached=details(index);
      if(localInfo_.title.empty())localInfo_.title=cached.title;
      if(localInfo_.author.empty())localInfo_.author=cached.author;
    }
    localInfoLines_.clear();
    const auto append=[&](const std::string& value) {
      // Use the same face and size for measurement and drawing. Fall back to
      // the existing script-aware renderer when the system face lacks glyphs.
      auto lines=wrapInfo(value,326,infoPx());
      localInfoLines_.insert(localInfoLines_.end(),lines.begin(),lines.end());
    };
    if(!localInfo_.publisher.empty())append(std::string(books::tr("Publisher"))+"  "+localInfo_.publisher);
    if(!localInfo_.language.empty())append(std::string(books::tr("Language"))+"  "+localInfo_.language);
    if(!localInfo_.series.empty()) {
      auto value=localInfo_.series;
      if(localInfo_.volume) {
        char number[32]{};
        std::snprintf(number,sizeof(number)," #%g",static_cast<double>(*localInfo_.volume));
        value+=number;
      }
      append(std::string(books::tr("Series"))+"  "+value);
    }
    if(!localInfo_.isbn.empty())append("ISBN  "+localInfo_.isbn);
    if(!localInfo_.asin.empty())append("ASIN  "+localInfo_.asin);
    if(!localInfo_.identifier.empty() && localInfo_.isbn.empty() && localInfo_.asin.empty())
      append(localInfo_.identifier);
    append(localInfo_.description.empty()?books::tr("No description"):localInfo_.description);
    localInfoScroll_=0;
    localInfoRoom_=static_cast<size_t>(std::max(1,(infoBottom()-INFO_BODY_Y+lift())/infoStep()));
    books::ReadingPosition saved;
    localInfoResume_=books::loadReadingPosition(books_[index].path,saved);
    openLibraryMenu(LibraryMenu::Info);
  }
  struct LibraryRow {std::string text;bool into=false,ticked=false;};
  std::vector<LibraryRow> libraryLabels() const {
    std::vector<LibraryRow> rows;
    const auto page=[](const char* label) {return LibraryRow{books::trTitle(label),true};};
    const auto act=[](const char* label) {return LibraryRow{books::trTitle(label)};};
    switch(libraryMenu_) {
      case LibraryMenu::Tools:
        rows={{books::trTitle("Favorites"),false,favoritesFilter_},page("Collections"),page("Series"),
              act("All books")};
        if(hasBookRow()) {
          rows.push_back(page("Book details"));
          rows.push_back(act(collections_.favorites.count(bookPath())?
                              "Remove favorite":"Add favorite"));
          rows.push_back(page("Collection membership"));
        }
        rows.push_back(page("Reading status"));
        if(hasBookRow())rows.push_back(page("Mark reading status"));
        rows.push_back(act("Export reading list"));
        rows.push_back(page("Online"));
        break;
      case LibraryMenu::StatusFilter:
        for(size_t i=0;i<4;++i)rows.push_back({books::trTitle(books::readingStatusLabel(static_cast<books::ReadingStatusFilter>(i)))+" ("+std::to_string(statusCounts_[i])+")",
                                               false,static_cast<size_t>(statusFilter_)==i});
        break;
      case LibraryMenu::StatusMark:
        rows={act("Mark unread"),act("Mark completed"),act("Automatic status")};
        break;
      case LibraryMenu::Collections:
        rows.push_back(page("New collection"));
        for(const auto& group:collections_.groups)rows.push_back({group.first,true});
        break;
      case LibraryMenu::Collection:
        rows={act("Browse collection"),page("Rename collection"),
              act(libraryDeleteArmed_?"Confirm delete collection":"Delete collection")};
        break;
      case LibraryMenu::Membership:
        for(const auto& group:collections_.groups)
          rows.push_back({group.first,false,group.second.count(bookPath())>0});
        if(collections_.groups.size()<books::Collections::maxCollections)
          rows.push_back(page("New collection"));
        break;
      default:break;
    }
    return rows;
  }
  bool storeCollections(books::Collections next) {
    if(hasBookRow()) {
      const auto& path=bookPath();
      if(books::collectionsContain(next,path) && !next.identities.count(path)) {
        const auto identity=books::collectionIdentity(path);
        if(books::Collections::validIdentity(identity))next.identities[path]=identity;
      }
    }
    for(auto it=next.identities.begin();it!=next.identities.end();) {
      if(!books::collectionsContain(next,it->first))it=next.identities.erase(it);
      else ++it;
    }
    if(!books::saveCollections(next)) {notice_="Cannot save collections";return false;}
    collections_=std::move(next);
    return true;
  }
  void startCollectionName(bool rename,bool forBook=false) {
    collectionCreateForBook_=forBook && hasBookRow()?bookPath():std::string();
    collectionRename_=rename;
    collectionInput_=rename?collectionName_:std::string();
    searchKey_=books::T9Keypad::Abc;
    keypad_.reset();
    openLibraryMenu(LibraryMenu::Name);
  }
  bool collectionNameInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    const bool touch=event.kind==K::TouchUp;
    if(action==A::Back || (touch && event.y<headH())) {
      const bool forBook=!collectionCreateForBook_.empty();
      collectionCreateForBook_.clear();
      openLibraryMenu(collectionRename_?LibraryMenu::Collection:
          forBook?LibraryMenu::Membership:LibraryMenu::Collections);
      return false;
    }
    bool activate=action==A::Confirm;
    if(action==A::Next)searchKey_=(searchKey_+1)%SEARCH_KEY_COUNT;
    if(action==A::Previous)searchKey_=(searchKey_+SEARCH_KEY_COUNT-1)%SEARCH_KEY_COUNT;
    if(touch && event.x>=KB_X && event.y>=KB_Y) {
      const auto col=(event.x-KB_X)/(KB_W+KB_GAP),row=(event.y-KB_Y)/(KB_H+KB_GAP);
      if(row<4 && col<4 && (event.x-KB_X)%(KB_W+KB_GAP)<KB_W &&
         (event.y-KB_Y)%(KB_H+KB_GAP)<KB_H) {
        searchKey_=static_cast<size_t>(4*row+col);activate=true;
      }
    }
    if(!activate)return false;
    if(keypad_.press(static_cast<int>(searchKey_),collectionInput_,books::Collections::maxNameBytes)!=
       books::T9Result::Done)return false;
    while(!collectionInput_.empty() && collectionInput_.back()==' ')collectionInput_.pop_back();
    const auto first=collectionInput_.find_first_not_of(' ');
    if(first!=std::string::npos)collectionInput_.erase(0,first);
    if(!collections_.nameAvailable(collectionInput_,collectionRename_?collectionName_:std::string()) ||
       (!collectionRename_ && collections_.groups.size()>=books::Collections::maxCollections)) {
      notice_="Collection name unavailable";return false;
    }
    auto next=collections_;
    if(collectionRename_) {
      auto existing=next.groups.extract(collectionName_);
      if(existing.empty()) {notice_="Collection name unavailable";return false;}
      existing.key()=collectionInput_;
      next.groups.insert(std::move(existing));
    } else {
      auto& group=next.groups[collectionInput_];
      if(!collectionCreateForBook_.empty())group.insert(collectionCreateForBook_);
    }
    if(!storeCollections(std::move(next)))return false;
    if(collectionFilter_==collectionName_ && collectionRename_)collectionFilter_=collectionInput_;
    collectionName_=collectionInput_;
    const bool forBook=!collectionCreateForBook_.empty();
    collectionCreateForBook_.clear();
    if(forBook) {
      openLibraryMenu(LibraryMenu::Membership);
      const auto group=collections_.groups.find(collectionName_);
      libraryChoice_=static_cast<size_t>(std::distance(collections_.groups.begin(),group));
    } else openLibraryMenu(LibraryMenu::Collection);
    return false;
  }
  void setLibraryFilter(bool favorites,std::string collection={},std::string series={}) {
    const std::string previous=hasBookRow()?bookPath():std::string();
    favoritesFilter_=favorites;
    collectionFilter_=std::move(collection);
    seriesFilter_=std::move(series);
    openLibraryMenu(LibraryMenu::None);
    refreshVisible();
    selectVisiblePath(previous);
  }
  bool libraryInput(books::LogicalAction action,const books::PhysicalEvent& event) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    const bool touch=event.kind==K::TouchUp;
    if(libraryMenu_==LibraryMenu::Name)return collectionNameInput(action,event);
    if(action==A::Back || (touch && event.y<headH())) {
      if(libraryMenu_==LibraryMenu::Collection) {
        openLibraryMenu(LibraryMenu::Collections);
        const auto group=collections_.groups.find(collectionName_);
        if(group!=collections_.groups.end())
          libraryChoice_=1+static_cast<size_t>(std::distance(collections_.groups.begin(),group));
      }
      else if(libraryMenu_==LibraryMenu::Tools ||
              (libraryMenu_==LibraryMenu::Info && !localInfoFromTools_))openLibraryMenu(LibraryMenu::None);
      else openLibraryMenu(LibraryMenu::Tools);
      return false;
    }
    if(libraryMenu_==LibraryMenu::Info) {
      if(action==A::Next && localInfoScroll_+localInfoRoom_<localInfoLines_.size())++localInfoScroll_;
      if(action==A::Previous && localInfoScroll_)--localInfoScroll_;
      if(action==A::Confirm || (touch && event.y>=actionY())) {
        openLibraryMenu(LibraryMenu::None);
        return true;
      }
      if(touch && event.y>=INFO_BODY_Y-lift()) {
        if(event.y<210 && localInfoScroll_)--localInfoScroll_;
        if(event.y>=210 && localInfoScroll_+localInfoRoom_<localInfoLines_.size())++localInfoScroll_;
      }
      return false;
    }
    const size_t rows=libraryMenu_==LibraryMenu::Series?seriesRows_.size():libraryLabels().size();
    if(!rows)return false;
    libraryChoice_=std::min(libraryChoice_,rows-1);
    if(action==A::Next || action==A::Previous) {
      if(action==A::Next && libraryChoice_+1<rows)++libraryChoice_;
      if(action==A::Previous && libraryChoice_)--libraryChoice_;
      libraryDeleteArmed_=false;notice_.clear();return false;
    }
    if(touch) {
      if(event.y>=footY()) {
        const size_t first=libraryChoice_/visibleRows()*visibleRows();
        if(event.x<140 && first>=visibleRows())libraryChoice_=first-visibleRows();
        if(event.x>=235 && first+visibleRows()<rows)libraryChoice_=first+visibleRows();
        libraryDeleteArmed_=false;
        return false;
      }
      if(event.x<12 || event.x>=362 || event.y<topY() || event.y>=footY())return false;
      const auto row=(libraryChoice_/visibleRows())*visibleRows()+(event.y-topY())/rowH();
      if(row>=rows)return false;
      if(libraryChoice_!=row)libraryDeleteArmed_=false;
      libraryChoice_=row;
    } else if(action!=A::Confirm)return false;
    notice_.clear();
    switch(libraryMenu_) {
      case LibraryMenu::Tools:
        if(libraryChoice_==rows-1) {
          openLibraryMenu(LibraryMenu::None);
          (void)enterOnline();
          break;
        }
        if(libraryChoice_==rows-2) {
          notice_=books::saveReadingList(root_)?"Saved: Reading list.csv":"Cannot save reading list";
          break;
        }
        if(libraryChoice_==(hasBookRow()?7u:4u)) {
          prepareStatusCounts();openLibraryMenu(LibraryMenu::StatusFilter);break;
        }
        if(hasBookRow() && libraryChoice_==8) {
          openLibraryMenu(LibraryMenu::StatusMark);break;
        }
        switch(libraryChoice_) {
          case 0:setLibraryFilter(!favoritesFilter_,collectionFilter_,seriesFilter_);break;
          case 1:openLibraryMenu(LibraryMenu::Collections);break;
          case 2:openLibraryMenu(LibraryMenu::Series);break;
          case 3:
            if(!books::saveReadingStatusFilter(books::ReadingStatusFilter::All)) {
              notice_="Cannot save setting";break;
            }
            statusFilter_=books::ReadingStatusFilter::All;
            setLibraryFilter(false);break;
          case 4:showLocalInfo();break;
          case 5: {
            auto next=collections_;
            const auto path=bookPath();
            if(!next.favorites.erase(path))next.favorites.insert(path);
            if(storeCollections(std::move(next))) {
              refreshVisible();
              if(!hasBookRow() || bookPath()!=path)openLibraryMenu(LibraryMenu::None);
            }
            break;
          }
          case 6:openLibraryMenu(LibraryMenu::Membership);break;
        }
        break;
      case LibraryMenu::StatusFilter: {
        const auto filter=static_cast<books::ReadingStatusFilter>(libraryChoice_);
        if(!books::saveReadingStatusFilter(filter)) {notice_="Cannot save setting";break;}
        const std::string previous=hasBookRow()?bookPath():std::string();
        statusFilter_=filter;
        openLibraryMenu(LibraryMenu::None);
        refreshVisible();selectVisiblePath(previous);
        break;
      }
      case LibraryMenu::StatusMark: {
        if(!hasBookRow()) {openLibraryMenu(LibraryMenu::None);break;}
        const auto index=selected();
        const auto path=bookPath();
        const auto value=libraryChoice_==0?books::ReadingStatusOverride::Unread:
            libraryChoice_==1?books::ReadingStatusOverride::Completed:books::ReadingStatusOverride::Automatic;
        if(!books::saveReadingStatusOverride(path,value)) {notice_="Cannot save setting";break;}
        statusCache_[index]=-1;
        openLibraryMenu(LibraryMenu::None);
        refreshVisible();selectVisiblePath(path);
        break;
      }
      case LibraryMenu::Collections:
        if(!libraryChoice_)startCollectionName(false);
        else {
          auto group=collections_.groups.begin();
          std::advance(group,libraryChoice_-1);
          collectionName_=group->first;
          openLibraryMenu(LibraryMenu::Collection);
        }
        break;
      case LibraryMenu::Collection:
        if(libraryChoice_==0)setLibraryFilter(favoritesFilter_,collectionName_,seriesFilter_);
        if(libraryChoice_==1)startCollectionName(true);
        if(libraryChoice_==2) {
          if(!libraryDeleteArmed_) {libraryDeleteArmed_=true;break;}
          auto next=collections_;
          next.groups.erase(collectionName_);
          if(storeCollections(std::move(next))) {
            if(collectionFilter_==collectionName_) {collectionFilter_.clear();refreshVisible();}
            openLibraryMenu(LibraryMenu::Collections);
          }
        }
        break;
      case LibraryMenu::Membership: {
        if(!hasBookRow()) {openLibraryMenu(LibraryMenu::None);break;}
        if(libraryChoice_==collections_.groups.size()) {
          startCollectionName(false,true);break;
        }
        auto next=collections_;
        auto group=next.groups.begin();
        std::advance(group,libraryChoice_);
        const auto path=bookPath();
        if(!group->second.erase(path))group->second.insert(path);
        if(storeCollections(std::move(next))) {
          refreshVisible();
          if(!hasBookRow() || bookPath()!=path)openLibraryMenu(LibraryMenu::None);
        }
        break;
      }
      case LibraryMenu::Series: {
        const auto key=seriesRows_[libraryChoice_]->first;
        const bool changed=seriesFilter_!=key;
        setLibraryFilter(favoritesFilter_,collectionFilter_,key);
        if(changed)selectVisiblePath({});
        break;
      }
      default:break;
    }
    return false;
  }
  void paintLibraryMenu() {
    if(libraryMenu_==LibraryMenu::Info) {
      const size_t index=selected();
      const int up=lift();
      drawBookCover(INFO_X,INFO_Y-up,index);
      if(!books::uiThemed())renderer_.drawRect(INFO_X-1,INFO_Y-1,INFO_W+2,INFO_H+2,true);
      const auto& title=localInfo_.title.empty()?books_[index].label:localInfo_.title;
      auto& ui=books::UiText::instance();
      const auto headingLine=[&](const std::string& line,int y,int px) {
        if(ui.available() && ui.drawable(line))
          uiDraw(INFO_TEXT_X,y,fitWidth(line,INFO_TEXT_W,px),px,INFO_TEXT_X+INFO_TEXT_W);
        else drawSmallLine(INFO_TEXT_X,y+18,line,INFO_TEXT_W,192);
      };
      const int titlePx=bookTitlePx(),titleStep=books::uiThemed()?titlePx+2:22;
      const auto titles=wrapInfo(title,INFO_TEXT_W,titlePx);
      for(size_t i=0;i<std::min<size_t>(2,titles.size());++i)
        headingLine(i==1 && titles.size()>2?titles[i]+" \u2026":titles[i],78-up+int(i)*titleStep,titlePx);
      const int authorY=books::uiThemed()?78-up+int(std::clamp<size_t>(titles.size(),1,2))*titleStep+2:123;
      headingLine(localInfo_.author,authorY,infoPx());
      if(!localInfo_.author.empty())books::paintSecond(display_,INFO_TEXT_X,authorY,INFO_TEXT_W,20);
      uint32_t ppm=0;
      if(books::loadShelfProgress(books_[index].path,ppm)) {
        const int percent=static_cast<int>(std::min(ppm,1000000u)/10000u);
        const auto progress=std::to_string(percent)+"%";
        drawCompactLabel(INFO_TEXT_X,155-up,progress.c_str(),150);
        drawBar(154,145-up,197,percent);
      } else if(!books::uiThemed()) {
        drawCompactLabel(INFO_TEXT_X,155,localInfoResume_?"Resume reading":"Open book",150);
      }
      const int step=infoStep();
      for(size_t row=0;row<localInfoRoom_ && localInfoScroll_+row<localInfoLines_.size();++row) {
        const auto& line=localInfoLines_[localInfoScroll_+row];
        const int y=INFO_BODY_Y-up+static_cast<int>(row)*step;
        if(!uiDraw(18,y,line,infoPx(),345))drawSmallLine(18,y+15,line,326);
      }
      drawScroll(INFO_BODY_Y-up,infoBottom(),localInfoScroll_,localInfoRoom_,localInfoLines_.size());
      return;
    }
    if(libraryMenu_==LibraryMenu::Name) {
      drawField(12,78,350,28);
      drawRowLabel(20,78,28,fitWidth(collectionInput_,330).c_str());
      for(size_t i=0;i<SEARCH_KEY_COUNT;++i) {
        const int x=KB_X+static_cast<int>(i%4)*(KB_W+KB_GAP);
        const int y=KB_Y+static_cast<int>(i/4)*(KB_H+KB_GAP);
        drawKeyAt(x,y,keypad_.label(static_cast<int>(i)),i==searchKey_);
      }
      return;
    }
    const auto labels=libraryLabels();
    const bool series=libraryMenu_==LibraryMenu::Series;
    const size_t rows=series?seriesRows_.size():labels.size();
    const auto page=(libraryChoice_/visibleRows())*visibleRows();
    for(size_t row=0;row<visibleRows() && page+row<rows;++row) {
      const size_t index=page+row;
      const int y=topY()+static_cast<int>(row)*rowH();
      const auto& label=series?seriesRows_[index]->second.label:labels[index].text;
      const auto count=series?std::to_string(seriesRows_[index]->second.volumes.size()):std::string();
      if(!series && labels[index].ticked)books::drawTick(display_,y,rowH());
      drawListRow(y,label,count,index==libraryChoice_,!series && labels[index].into);
    }
    if(!rows)drawRowLabel(books::uiMetrics().textX,106-lift(),32,libraryMenu_==LibraryMenu::Series?
        (seriesScan_<books_.size()?"Indexing series...":"No series"):"No collections");
    if(books::uiThemed())books::paintScroll(display_,int(page),int(visibleRows()),int(rows),topY());
    else {
      if(page>=visibleRows())drawRowLabel(49,269,38,"<");
      if(page+visibleRows()<rows)drawRowLabel(306,269,38,">");
    }
  }
  static std::string activityCount(uint64_t count,const char* unit) {
    return std::to_string(count)+" "+books::tr(unit);
  }
  static std::string activitySummary(const books::ReadingTotals& totals) {
    return activityCount(totals.seconds/60,"min")+" "+activityCount(totals.seconds%60,"sec")+
        " · "+activityCount(totals.pages,"pages")+" · "+activityCount(totals.completed,"finished");
  }
  void paintActivity() {
    if(activityScreen_==ActivityScreen::ByBook) {
      if(activityBooks_.empty())drawRowLabel(books::uiMetrics().textX,topY(),rowH(),"No reading activity");
      const auto start=activityRow_/visibleRows()*visibleRows();
      for(size_t i=start;i<activityBooks_.size() && i<start+visibleRows();++i)
        drawListRow(topY()+static_cast<int>(i-start)*rowH(),activityBooks_[i]->title,
                   activitySummary(activityBooks_[i]->totals),i==activityRow_);
      books::paintScroll(display_,int(start),int(visibleRows()),int(activityBooks_.size()),topY());
      return;
    }
    const auto date=books::readingDay(std::time(nullptr));
    const auto today=activityStats_->totals(date);
    if(activityScreen_==ActivityScreen::Statistics) {
      const auto week=activityStats_->totals(date,7);
      drawListRow(topY(),books::trTitle("Today"),activitySummary(today),false);
      drawListRow(topY()+rowH(),books::trTitle("Last 7 days"),activitySummary(week),false);
      const uint64_t averagePages=(week.pages*10+3)/7;
      const std::string pages=std::to_string(averagePages/10)+"."+
          activityCount(averagePages%10,"pages");
      drawListRow(topY()+2*rowH(),books::trTitle("Daily average (7 days)"),
          activityCount(week.seconds/7/60,"min")+" "+activityCount(week.seconds/7%60,"sec")+
          " · "+pages,false);
      drawListRow(topY()+3*rowH(),books::trTitle("By book"),{},true,true);
      return;
    }
    const auto goalProgress=[](uint64_t done,unsigned target,const char* unit) {
      if(!target)return std::string(books::tr("Off"));
      return std::to_string(done)+" / "+activityCount(target,unit);
    };
    const auto [streak,longest]=activityStats_->streaks(date);
    drawListRow(topY(),books::trTitle("Daily minute goal"),
        goalProgress(today.seconds/60,readingGoals_.minutes,"min"),activityRow_==0);
    drawListRow(topY()+rowH(),books::trTitle("Daily page goal"),
        goalProgress(today.pages,readingGoals_.pages,"pages"),activityRow_==1);
    drawListRow(topY()+2*rowH(),books::trTitle("Current streak"),activityCount(streak,"days"),false);
    drawListRow(topY()+3*rowH(),books::trTitle("Longest streak"),activityCount(longest,"days"),false);
  }
  void paint() {
    renderer_.clearScreen(0xff);
    const std::string title=pageTitle();
    if(!books::drawBarTitle(display_,title,barH())) {
      const std::string name=fitWidth(title,280);
      drawRowLabel((375-renderer_.getTextWidth(1,name.c_str()))/2,0,barH(),name.c_str());
    }
    books::paintBar(display_,0,0,375,barH());
    const bool none=tools() && visible_.size()==1 &&
        (favoritesFilter_ || !collectionFilter_.empty() || !seriesFilter_.empty() || statusFilter_!=books::ReadingStatusFilter::All);
    if(fontManager_) {
      const size_t start=(fontSelection_/visibleRows())*visibleRows();
      for(size_t row=0;row<visibleRows() && start+row<books::fontPackCount;++row) {
        const size_t index=start+row;
        const auto& pack=books::fontPacks[index];
        char size[40]{};
        std::snprintf(size,sizeof size,"%.1f MiB",double(pack.bytes)/1048576.);
        const std::string detail=books::fontPackHasFiles(pack)?
            books::trTitle(fontRemoveArmed_ && index==fontSelection_?"Confirm remove font":"Remove font"):
            std::string(books::tr("Download"))+" · "+size;
        drawListRow(topY()+static_cast<int>(row)*rowH(),books::tr(pack.label),detail,index==fontSelection_);
      }
      books::paintScroll(display_,int(start),int(visibleRows()),int(books::fontPackCount),topY());
    } else if(libraryMenu_!=LibraryMenu::None) {
      paintLibraryMenu();
    } else if(jumpOpen_) {
      paintJump();
    } else if(activityOpen()) {
      paintActivity();
    } else if(flowSettings_) {
      const int row=books::uiMetrics().row,first=flowSettingFirst(),shown=flowSettingRows();
      for(int i=first;i<FLOW_SETTING_ROWS && i<first+shown;++i) {
        const int y=FLOW_SETTINGS_Y+(i-first)*row;
        const bool setting=i<books::FlowLook::Count;
        drawSettingRow(y,row,books::trTitle(setting?books::FlowLook::name(i):"Reset to defaults"),
                       setting?books::trTitle(flowLook_.label(i)):std::string(),i==flowSetting_);
      }
      books::paintScroll(display_,first,shown,FLOW_SETTING_ROWS,FLOW_SETTINGS_Y);
    } else if(optionsOpen_) {
      const std::array<std::string,OPTION_COUNT> labels{
        books::tr("Sort"),books::tr("Browse Style"),books::trTitle("Cover Flow settings"),books::tr("Font Store"),books::tr("Online"),
        books::trTitle("Reading statistics"),books::trTitle("Streaks and goals")};
      const std::array<std::string,OPTION_COUNT> details{
        books::trTitle(books::shelfSortLabel(sortMode_)),books::trTitle(viewLabel()),{},{},{},{},{}};
      const int visible=static_cast<int>(visibleRows()),start=optionSelection_/visible*visible;
      for(int row=start;row<OPTION_COUNT && row<start+visible;++row)
        drawListRow(topY()+(row-start)*rowH(),labels[row],details[row],row==optionSelection_,details[row].empty());
      books::paintScroll(display_,start,visible,OPTION_COUNT,topY());
    } else if(serverScreen()) {
      paintServers();
    } else if(onlineMode_ && !searchEditing_ && detailsOpen_) {
      paintDetails();
    } else if(onlineMode_ && !searchEditing_) {
      if(onlineEntries_.empty()) {
        renderer_.drawText(1,20,120,books::tr("No EPUBs or folders"));
      }
      const size_t start=(onlineSelection_/visibleRows())*visibleRows();
      for(size_t row=0;row<visibleRows() && start+row<onlineEntries_.size();++row) {
        const size_t index=start+row;
        const int y=topY()+static_cast<int>(row)*rowH();
        const bool active=index==onlineSelection_;
        const auto& entry=onlineEntries_[index];
        const bool own=entry.kind==books::OpdsEntry::Kind::Search || entry.kind==books::OpdsEntry::Kind::More;
        drawListRow(y,own?books::trTitle(entry.title):entry.title,entry.author,active,true);
      }
      books::paintScroll(display_,int(start),int(visibleRows()),int(onlineEntries_.size()),topY());
    } else if(!browsing_) {
      constexpr int textX=88;
      const int up=lift();
      const bool multiple=recentIndices_.size()>1;
      const int textRight=multiple?HOME_NAV_X-8:HOME_CARD_RIGHT-4;
      const int textWidth=textRight-textX;
      if(!books_.empty()) {
        drawBookCover(HOME_COVER_X,HOME_COVER_Y-up,current_,HOME_COVER_W,HOME_COVER_H);
        const auto& info=details(current_);
        const auto& title=info.title.empty()?books_[current_].label:info.title;
        drawCompactLabel(textX,94-up,books::trTitle(recentIndices_.empty()?"Current book":"Recently read").c_str(),145,textRight);
        books::paintSecond(display_,textX,HOME_COVER_Y-up-2,textWidth,20);
        auto& ui=books::UiText::instance();
        const auto line=[&](const std::string& value,int y,int px,int scale) {
          if(value.empty())return;
          if(ui.available() && ui.drawable(value))
            uiDraw(textX,y,fitWidth(value,textWidth,px),px,textRight);
          else if(!drawSmallLine(textX,y+px,value,textWidth,scale))
            drawCompactLabel(textX,y+px,value.c_str(),scale,textRight);
        };
        line(title,98-up,bookTitlePx(),192);
        line(info.author,122-up,shelfSmallPx(),150);
        books::paintSecond(display_,textX,122-up,textWidth,20);
        uint32_t ppm=0;
        if(books::loadShelfProgress(books_[current_].path,ppm)) {
          const unsigned percent=std::min(ppm,1000000u)/10000u;
          const auto label=std::to_string(percent)+"%";
          drawCompactLabel(textX,155-up,label.c_str(),138,textX+48);
          drawBar(textX+52,145-up,textRight-textX-52,static_cast<int>(percent));
        }
        if(multiple) {
          const bool before=recentChoice_>0,after=recentChoice_+1<recentIndices_.size();
          if(books::uiThemed()) {
            if(before)books::drawArrow(display_,307.f,120.5f-up,-1);
            if(after)books::drawArrow(display_,342.f,120.5f-up,1);
          } else {
            if(before)drawCompactLabel(300,115,"<",176,HOME_NAV_MID);
            if(after)drawCompactLabel(337,115,">",176,HOME_CARD_RIGHT);
          }
          if(homeSelection_==-1)books::paintSelection(display_,HOME_NAV_X,83-up,HOME_CARD_RIGHT-HOME_NAV_X,75);
        }
      } else {
        drawRowLabel(books::uiMetrics().textX,90-up,50,"No books yet");
      }
      static constexpr const char* homeLabels[]={"Continue reading","Browse files","Options"};
      for(int row=books_.empty()?1:0;row<static_cast<int>(std::size(homeLabels));++row) {
        const int y=homeTop()+row*homeRowStep();
        drawRowLabel(books::uiMetrics().textX,y,homeRowH(),books::trTitle(homeLabels[row]).c_str());
        books::drawChevron(display_,y,homeRowH(),homeSelection_==row);
        if(homeSelection_==row)books::paintSelection(display_,12,y,350,homeRowH());
      }
    } else if(searchEditing_) {
      // The Q2's T9 keyboard: field, the open key's letters, 4x4 keypad.
      if(!fieldEditing_ && !onlineSearching_ && !searchQuery_.empty()) {
        drawCompactLabel(20,56,matchCount().c_str(),136);
        books::paintSecond(display_,0,40,375,20);
      }
      drawField(12,62,351,28);
      const int pending=keypad_.pendingKey();
      std::string shown=searchQuery_;
      if(fieldEditing_ && fieldIndex_==3)  // a password: only the open letter shows
        for(size_t i=0;i<shown.size();++i)
          if(i+1<shown.size() || pending<0)shown[i]='*';
      while(shown.size()>30)shown.erase(0,1);
      auto& ui=books::UiText::instance();
      const int fieldPx=books::uiMetrics().barPx;
      const bool smooth=books::uiThemed() && ui.available() && ui.drawable(shown);
      if(smooth) {
        while(ui.width(shown,fieldPx)>330)shown.erase(0,1);
        uiDraw(20,62+(28-ui.lineHeight(fieldPx))/2,shown,fieldPx,355);
      } else drawCompactLabel(20,84,shown.c_str(),176);
      const auto width=[&](const std::string& text) {
        if(smooth)return ui.width(text,fieldPx);
        int w=0;
        for(unsigned char ch:text) {
          int32_t advance=0;int top=0;
          if(renderer_.getCodepointMetrics(1,ch,EpdFontFamily::REGULAR,advance,top))
            w+=fp4::toPixel(advance*176/256);
        }
        return w;
      };
      // caret, after the text (under the letter still open to the next press)
      const int caretX=20+width(shown);
      if(pending>=0 && !shown.empty()) {
        const int w=width(shown.substr(shown.size()-1));
        renderer_.fillRect(caretX-w,86,w,2,true);
      } else renderer_.fillRect(caretX+1,66,2,20,true);
      if(pending>=0) {  // the open key's letters, the typed one inverted
        const std::string set=keypad_.letters(pending);
        for(size_t i=0;i<set.size();++i) {
          const int x=20+static_cast<int>(i)*24;
          const char one[2]={set[i],0};
          drawCompactLabel(x+6,106,one,150);
          if(static_cast<int>(i)==keypad_.pendingIndex())books::paintKey(display_,x,92,22,18,true,6);
        }
      }
      for(int key=0;key<static_cast<int>(SEARCH_KEY_COUNT);++key) {
        const int x=KB_X+(key%4)*(KB_W+KB_GAP), y=KB_Y+(key/4)*(KB_H+KB_GAP);
        const bool fn=books::T9Keypad::functionKey(key);
        const bool focus=static_cast<size_t>(key)==searchKey_;
        const std::string label=keypad_.label(key);
        if(books::drawKey(display_,x,y,KB_W,KB_H,books::tr(label),focus))continue;
        // Function keys are dark, as Q2's; the wheel's key is inverted.
        if(!fn) {
          drawField(x,y,KB_W,KB_H);
          renderer_.drawLine(x+1,y+KB_H,x+KB_W-1,y+KB_H,true);  // the key's foot
        }
        int width=0;
        const int scale=label.size()>3?150:176;
        for(unsigned char ch:label) {
          int32_t advance=0;int top=0;
          if(renderer_.getCodepointMetrics(1,ch,EpdFontFamily::REGULAR,advance,top))
            width+=fp4::toPixel(advance*scale/256);
        }
        const int tx=x+(KB_W-width)/2;
        drawCompactLabel(tx,y+25,label.c_str(),scale);
        // Function keys dark, as the Q2's own keyboard; the wheel's key is
        // the selection.
        if(fn)books::paintKey(display_,x,y,KB_W,KB_H);
        if(focus) {
          books::paintKey(display_,x,y,KB_W,KB_H,true);
          renderer_.drawRect(x-1,y-1,KB_W+2,KB_H+2,true);
        }
      }
    } else {
      std::string where;
      if(folderMode()) {  // where you are instead of the count
        where=books::shelfBreadcrumb(folder_,24);
        if(where.compare(0,5,"Books")==0)where=books::tr("Books")+where.substr(5);
      } else {
        const auto group=series_.find(seriesFilter_);
        if(!collectionFilter_.empty())where=collectionFilter_;
        else if(group!=series_.end())where=group->second.label;
        if(favoritesFilter_)where=where.empty()?books::tr("Favorites"):"* "+where;
        if(statusFilter_!=books::ReadingStatusFilter::All) {
          const std::string label=books::trTitle(books::readingStatusLabel(statusFilter_));
          where=where.empty()?label:label+" / "+where;
        }
      }
      if(where.empty() && !searchQuery_.empty())where=matchCount();
      if(none && books::uiThemed())where=books::tr("No books yet");
      const int tools=books::uiThemed()?barH()+21:61,left=books::uiThemed()?22:16;
      drawCompactLabel(left,tools,where.c_str(),145,146);
      books::paintQuiet(display_,0,barH(),150,headH()-barH());
      drawCompactLabel(155,tools,"Search",145,227);
      if(canJump())drawCompactLabel(243,tools,"A-Z",145,283);
      drawCompactLabel(libraryX(),tools,"Library",145,books::uiThemed()?374:360);
      if(gridActive()) paintGrid();
      else if(flowActive()) {
        const size_t index=visible_[selected_];
        const bool guide=index==books_.size();
        const books::ShelfDetails guideDetails{books::tr(books::userGuideLabel),books::userGuideSubtitle};
        const auto& info=guide?guideDetails:details(index);
        const auto title=info.title.empty()?books_[index].label:info.title;
        const auto caption=[this](const std::string& value,int y,int px,int width,bool quiet=true) {
          if(value.empty())return;
          auto& ui=books::uiFace(px);
          if(ui.available()&&ui.drawable(value)) {
            const auto text=fitWidth(value,width,px);
            uiDraw((375-ui.width(text,px))/2,y,text,px,375);
            if(quiet)books::paintQuiet(display_,0,y,375,ui.lineHeight(px));
          } else {
            const auto text=fitWidth(value,width);
            drawRowLabel((375-renderer_.getTextWidth(1,text.c_str()))/2,y,20,text.c_str());
          }
        };
        // Q2 Pod's: the name and the artist, Classic's in one size.
        const bool classic=books::uiClassic();
        if(books::uiThemed()) {
          caption(title,240,classic?27:24,300,false);
          caption(info.author,classic?264:268,classic?27:20,270,!classic || !books::q2Look().light);
        } else {
          caption(title,243,19,275,false);
          caption(info.author,266,15,235);
        }
        if(flowProgressIndex_!=index) {
          flowProgressIndex_=index;
          uint32_t ppm=0;
          flowProgressPercent_=!guide && books::loadShelfProgress(books_[index].path,ppm)?int(ppm/10000u):-1;
        }
        if(flowProgressPercent_>=0) {
          const auto percent=std::to_string(flowProgressPercent_)+"%";
          caption(percent,books::uiThemed()?292:287,shelfSmallPx(),135);
        }
      } else {
        const size_t start=(selected_/visibleRows())*visibleRows();
        const size_t first=folderRows();
        for(size_t row=0;row<visibleRows() && start+row<rowCount();++row) {
          const size_t filtered=start+row;
          const int y=topY()+static_cast<int>(row)*rowH();
          const bool active=filtered==selected_;
          if(filtered<first) {
            drawListRow(y,folders_[filtered],"",active,true);
            continue;
          }
          const size_t index=visible_[filtered-first];
          if(index==books_.size()) {
            drawListRow(y,books::tr(books::userGuideLabel),books::userGuideSubtitle,active);
            continue;
          }
          const auto& info=details(index);
          drawListRow(y,info.title.empty()?books_[index].label:info.title,info.author,active);
        }
        books::paintScroll(display_,int(start),int(visibleRows()),int(rowCount()),topY());
      }
    }
    const std::string action=detailsOpen() && !searchEditing_?(detailsOnCard_?"Show on card":"Download"):
        libraryMenu_==LibraryMenu::Info?(localInfoResume_?"Resume reading":"Open book"):std::string();
    if(books::uiThemed()) {
      if(!action.empty()) {
        const auto label=books::trTitle(action);
        drawRowLabel(books::uiMetrics().textX,actionY(),books::uiMetrics().row,label.c_str());
        books::drawChevron(display_,actionY(),books::uiMetrics().row,true);
        invertRect(0,actionY(),375,books::uiMetrics().row);
      }
      if(!notice_.empty())books::paintToast(display_,books::tr(notice_));
      return;
    }
    if(flowSettings_) {  // its rows reach into the strip: a notice goes in the bar's place
      if(!notice_.empty()) {
        renderer_.fillRect(0,barH()+2,375,30,false);
        drawRowLabel(books::uiMetrics().textX,barH()+2,30,clippedLabel(books::tr(notice_),36).c_str());
      }
      return;
    }
    // The footer strip holds notices, page counts and screen actions.
    const bool byBook=activityScreen_==ActivityScreen::ByBook;
    const size_t rows=byBook?activityBooks_.size()
      :optionsOpen_ && !activityOpen() && !fontManager_?size_t(OPTION_COUNT):0;
    const std::string footer=!notice_.empty()?clippedLabel(books::tr(notice_),24)
      :!action.empty()?books::trTitle(action):none?books::tr("No books yet")
      :rows>visibleRows()?std::to_string((byBook?activityRow_:size_t(optionSelection_))/visibleRows()+1)+"/"+
          std::to_string((rows+visibleRows()-1)/visibleRows()):std::string();
    if(!footer.empty()) {
      // Inset from the Q2's rounded bottom corners (MenuLayout::cornerX).
      const int lineH=renderer_.getLineHeight(1);
      const int footerX=books::MenuLayout::cornerX(269+(51-lineH)/2,lineH);
      drawRowLabel(footerX,269,51,footer.c_str());
      books::paintBar(display_,0,269,375,51);  // the footer strip
    }
  }
  std::string pageTitle() const {
    static const char* const fieldNames[4]={"Server name","Catalog URL","User name","Password"};
    switch(libraryMenu_) {
      case LibraryMenu::Info:return books::trTitle("Book details");
      case LibraryMenu::Collections:return books::trTitle("Collections");
      case LibraryMenu::Collection:return collectionName_;
      case LibraryMenu::Membership:return books::trTitle("Collection membership");
      case LibraryMenu::Series:return books::trTitle("Series");
      case LibraryMenu::StatusFilter:return books::trTitle("Reading status");
      case LibraryMenu::StatusMark:return books::trTitle("Mark reading status");
      case LibraryMenu::Name:return books::trTitle(collectionRename_?"Rename collection":"New collection");
      case LibraryMenu::Tools:return books::trTitle("Library");
      case LibraryMenu::None:break;
    }
    if(onlineMode_ && !optionsOpen_) {
      if(searchEditing_)return books::trTitle(!fieldEditing_?"Search catalog":
          onlineScreen_==OnlineScreen::Sync && fieldIndex_==1?"Server URL":fieldNames[std::min<size_t>(fieldIndex_,3)]);
      if(onlineScreen_==OnlineScreen::Receive)return books::trTitle("Receive books");
      if(onlineScreen_==OnlineScreen::Sync)return books::trTitle("Progress sync");
      if(onlineScreen_==OnlineScreen::Form)return books::trTitle(formIndex_<0?"New server":"Edit server");
      if(onlineScreen_==OnlineScreen::Servers)
        return books::trTitle(serverEditMode_?"Choose a server to edit":"Catalog servers");
      return detailsOpen_?books::trTitle("Book details"):onlineTitle_;
    }
    return books::trTitle(
        activityScreen_==ActivityScreen::Statistics?"Reading statistics":
        activityScreen_==ActivityScreen::ByBook?"Reading by book":
        activityScreen_==ActivityScreen::Goals?"Streaks and goals":
        jumpOpen_?"A-Z":fontManager_?"Font Store":flowSettings_?"Cover Flow settings":optionsOpen_?"Options":
        searchEditing_?"Search library":"Books");
  }
  // A field, or a key before its selection.
  void drawField(int x,int y,int w,int h) {
    if(books::uiThemed())books::paintKey(display_,x,y,w,h,false,8);
    else renderer_.drawRect(x,y,w,h,true);
  }
  void drawKeyAt(int x,int y,const std::string& label,bool on) {
    if(books::drawKey(display_,x,y,KB_W,KB_H,books::tr(label),on))return;
    drawRowLabel(x+8,y,KB_H,label.c_str());
    drawField(x,y,KB_W,KB_H);
    if(on)books::paintKey(display_,x,y,KB_W,KB_H,true);
  }
  // How many books the search finds (the User Guide isn't one).
  std::string matchCount() const {
    return std::to_string(visible_.size()-1)+" "+books::tr("Matches");
  }
  // Where the shelf's Library label starts.
  static int libraryX() {
    if(!books::uiThemed())return 301;
    const int px=books::uiMetrics().detailPx;
    return std::min(301,372-books::uiFace(px).width(books::tr("Library"),px));
  }
  // A book's progress.
  void drawBar(int x,int y,int width,int percent) {
    if(books::uiThemed())return books::paintProgress(display_,x,y,width,8,width*percent/100);
    renderer_.drawRect(x,y,width,9,true);
    if(percent>0)renderer_.fillRect(x+1,y+1,(width-2)*percent/100,7,true);
  }
  // Which of the text's lines, between top and bottom, show.
  void drawScroll(int top,int bottom,size_t first,size_t shown,size_t total) {
    if(total<=shown)return;
    if(books::uiThemed())return books::paintScroll(display_,int(first),int(shown),int(total),top,bottom);
    const int height=bottom-top,thumb=std::max(8,int(height*shown/total));
    const int y=top+int((height-thumb)*first/(total-shown));
    renderer_.fillRect(358,y,3,thumb,true);
  }
  // A catalog book: cover left, title and author right, the description
  // under them (the wheel scrolls it); OK downloads.
  void paintDetails() {
    const int cx=16,cy=80-lift(),cw=books::OpdsCover::width,ch=books::OpdsCover::height;
    if(!books::uiThemed())renderer_.drawRect(cx-1,cy-1,cw+2,ch+2,true);
    // Title: up to two lines, then the author and the description.
    const auto line=[&](const std::string& text,int y,int px) {
      if(!uiDraw(DETAILS_X,y,fitWidth(text,DETAILS_W,px),px,DETAILS_X+DETAILS_W))
        (void)drawSmallLine(DETAILS_X,y+px,text,DETAILS_W,px>=20?192:150);
    };
    int y=cy-2;
    const int titlePx=books::uiThemed()?bookTitlePx():20;
    const auto titles=wrapInfo(detailsEntry_.title,DETAILS_W,titlePx);
    for(size_t i=0;i<std::min<size_t>(2,titles.size());++i,y+=24)
      line(i==1 && titles.size()>2?titles[i]+" \u2026":titles[i],y,titlePx);
    if(!detailsEntry_.author.empty()) {
      line(detailsEntry_.author,y,infoPx());
      books::paintSecond(display_,DETAILS_X,y,DETAILS_W,infoStep());
      y+=infoStep();
    }
    y+=6;
    const int bottom=infoBottom(),step=infoStep(),room=std::max(1,(bottom-y)/step);
    detailsRoom_=static_cast<size_t>(room);
    for(int i=0;i<room && detailsScroll_+static_cast<size_t>(i)<detailsLines_.size();++i)
      line(detailsLines_[detailsScroll_+static_cast<size_t>(i)],y+i*step,infoPx());
    drawScroll(y,bottom,detailsScroll_,detailsRoom_,detailsLines_.size());
    if(detailsOnCard_)drawCompactLabel(cx,cy+ch+20,"On the card",140);
  }
  static std::string trimConnectedLeft(std::string text) {
    while(!text.empty() && text.front()==' ')text.erase(0,1);
    return text;
  }
  // "Receive books": the address to type, what is arriving, what came.
  void paintReceiver() {
    if(!receiver_)return;
    const auto status=receiver_->status();
    const int x=books::uiMetrics().textX,width=362-x,step=std::max(infoStep(),20);
    int y=topY()+4;
    const auto line=[&](const std::string& text,int px,bool quiet=false) {
      const int height=std::max(step,px+6);
      if(!uiDraw(x,y,fitWidth(text,width,px),px,362))(void)drawSmallLine(x,y+px,text,width,px>=20?192:150);
      if(quiet)books::paintSecond(display_,x,y,width,height);
      y+=height;
    };
    const auto wrapped=[&](const std::string& text) {
      for(const auto& row:wrapInfo(text,width,infoPx()))line(row,infoPx(),true);
    };
    if(receiverAddress_.empty()) {
      line(books::tr("Wi-Fi is off"),26);
      y+=6;
      wrapped(books::tr("Turn Wi-Fi on in Quick Settings, then open this again."));
      return;
    }
    line(receiverAddress_,30);
    y+=2;
    wrapped(std::string(books::tr("Koona Books: Devices, +, Shanling Q2, this address")));
    wrapped(std::string(books::tr("Browser"))+": http://"+receiverAddress_+":"+std::to_string(receiver_->port()));
    y+=10;
    if(!status.file.empty()) {
      const int percent=status.total?static_cast<int>(std::min<uint64_t>(100,status.bytes*100/status.total)):0;
      line(status.file,infoPx()+2);
      drawBar(x,y+4,width,percent);
      y+=20;
    } else if(!status.problem.empty())line(books::tr(status.problem),infoPx()+2);
    else if(!status.saved)line(books::tr("Waiting for books"),infoPx()+2);
    if(status.saved)line(std::string(books::tr("Received"))+": "+std::to_string(status.saved),infoPx()+2);
  }
  // The saved catalogs, or the form for one of them.
  void paintServers() {
    if(onlineScreen_==OnlineScreen::Receive)return paintReceiver();
    const bool form=serverForm(),sync=onlineScreen_==OnlineScreen::Sync;
    const size_t rows=form?formRows():serverRows();
    const size_t pick=form?formSelection_:serverSelection_;
    const size_t start=(pick/visibleRows())*visibleRows();
    for(size_t row=0;row<visibleRows() && start+row<rows;++row) {
      const size_t index=start+row;
      const int y=topY()+static_cast<int>(row)*rowH();
      std::string title,detail;
      bool into=!form || index<(sync?3u:4u);
      if(sync && index>=3) {
        title=books::trTitle(index==3?"Progress sync":"Save and sign in");
        if(index==3)detail=books::tr(syncEnabled_?"On":"Off");
      } else if(form) {
        const size_t field=formFieldOf(index);
        static const char* const labels[6]={"Name","URL","User","Password","Save","Delete server"};
        title=books::trTitle(labels[field]);
        if(field<4) {
          std::string value=*formField(field);
          if(field==3)value=std::string(std::min<size_t>(value.size(),12),'*');
          if(field==0 && value.empty())value=books::tr("(the host name)");
          else if(value.empty())value=books::tr("(none)");
          detail=value;
        }
        if(field==5 && formDeleteArmed_)title=books::trTitle("Press again to delete");
      } else if(index<config_.servers.size()) {
        const auto& server=config_.servers[index];
        title=books::opdsServerLabel(server);
        const auto url=books::parseHttpUrl(server.url);
        detail=std::string(url.secure?"https://":"http://")+url.host+
               (server.username.empty()?"":"  ("+server.username+")");
      } else if(serverEditMode_)title=books::tr("Cancel"),into=false;
      else if(index==config_.servers.size())title=books::trTitle("Add OPDS server");
      else if(index==receiveRow()) {
        title=books::trTitle("Receive books");
        detail=books::tr("From Koona Books or a browser");
      } else if(index==receiveRow()+1) {
        title=books::trTitle("Progress sync");
        detail=config_.syncConfigured()?config_.username+" @ "+books::parseHttpUrl(config_.syncUrl).host:
            std::string(books::tr("Off"));
      } else title=books::trTitle("Edit a server");
      drawListRow(y,title,detail,index==pick,into);
    }
    books::paintScroll(display_,int(start),int(visibleRows()),int(rows),topY());
  }
  FlowSlot& coverSlot(size_t index,size_t first,size_t end) {
    for(auto& slot:flowSlots_)if(slot.used && slot.index==index)return slot;
    auto* target=&flowSlots_[0];
    for(auto& slot:flowSlots_) {
      const auto it=std::find(visible_.begin()+first,visible_.begin()+end,slot.index);
      if(!slot.used || it==visible_.begin()+end) {target=&slot;break;}
    }
    *target={};
    target->index=index;target->used=true;
    (void)books::loadFlowCover(books_[index].path,target->cover);
    uint32_t ppm=0;
    if(gridActive() && books::loadShelfProgress(books_[index].path,ppm))
      target->progress=static_cast<int>(ppm/10000u);
    return *target;
  }
  const books::FlowCover& flowCoverAt(size_t row) {
    const size_t index=visible_[row];
    if(index==books_.size())return books::shelf_art::guideCover();
    const size_t first=static_cast<size_t>(std::max(0,int(std::floor(flowPosition_-books::flow::reach))));
    const size_t end=std::min(visible_.size(),
        static_cast<size_t>(std::ceil(flowPosition_+books::flow::reach)));
    const auto& cover=coverSlot(index,first,end).cover;
    return cover.valid()?cover:books::shelf_art::defaultCover();
  }
  FlowSlot& gridSlot(size_t index,size_t start) {
    const size_t folders=folderRows();
    const size_t first=start>folders?start-folders:0;
    const size_t end=std::min(rowCount(),start+books::grid::pageSize)-folders;
    return coverSlot(index,first,end);
  }
  void paintJump() {
    const size_t start=jumpSelection_/JUMP_PAGE*JUMP_PAGE;
    for(size_t cell=0;cell<JUMP_PAGE && start+cell<jumpGroups_.size();++cell) {
      const int x=JUMP_X+int(cell%JUMP_COLS)*JUMP_W;
      const int y=JUMP_Y-lift()+int(cell/JUMP_COLS)*JUMP_H;
      const auto& label=jumpGroups_[start+cell].label;
      if(books::drawKey(display_,x,y,JUMP_W-4,JUMP_H-4,label,start+cell==jumpSelection_))continue;
      const auto& text=fitWidth(label,JUMP_W-14);
      drawRowLabel(x+7,y,JUMP_H-4,text.c_str());
      if(start+cell==jumpSelection_)books::paintKey(display_,x,y,JUMP_W-4,JUMP_H-4,true);
      else drawField(x,y,JUMP_W-4,JUMP_H-4);
    }
    const bool before=start>=JUMP_PAGE,after=start+JUMP_PAGE<jumpGroups_.size();
    if(books::uiThemed()) {
      if(before)books::drawArrow(display_,53.f,286.f,-1);
      if(after)books::drawArrow(display_,310.f,286.f,1);
    } else {
      if(before)drawRowLabel(48,269,34,"<");
      if(after)drawRowLabel(305,269,34,">");
    }
  }
  void paintGrid() {
    namespace grid=books::grid;
    const size_t start=grid::pageStart(selected_),folders=folderRows();
    for(int cell=0;cell<grid::pageSize && start+cell<rowCount();++cell) {
      const size_t row=start+cell;
      const auto [x,y]=grid::tile(cell);
      const bool folder=row<folders;
      const size_t index=folder?books_.size():visible_[row-folders];
      const bool guide=!folder && index==books_.size();
      std::string title;
      int progress=-1;
      if(folder) {
        title=folders_[row];
        renderer_.drawRect(x+29,y+27,52,32,true);
        renderer_.drawRect(x+29,y+21,22,7,true);
      } else if(guide)title=books::tr(books::userGuideLabel);
      else {
        const auto& info=details(index);
        title=info.title.empty()?books_[index].label:info.title;
        progress=gridSlot(index,start).progress;
      }
      if(books::uiThemed()) {
        if(row==selected_)books::paintTile(display_,x,y,grid::tileWidth,grid::tileHeight-2);
      } else if(row==selected_)renderer_.drawRoundedRect(x,y,grid::tileWidth,grid::tileHeight-2,2,5,true);
      else renderer_.drawRect(x,y,grid::tileWidth,grid::tileHeight-2,true);
      if(progress>=0) {
        renderer_.drawLine(x+13,y+72,x+96,y+72,true);
        if(progress>0)renderer_.fillRect(x+13,y+71,progress*84/100,3,true);
      }
      constexpr int maxWidth=grid::tileWidth-12;
      constexpr int px=14;
      auto& ui=books::uiFace(px);
      if(ui.available()&&ui.drawable(title)) {
        const auto label=fitWidth(title,maxWidth,px);
        uiDraw(x+(grid::tileWidth-ui.width(label,px))/2,y+76,label,px,x+grid::tileWidth-5);
      } else {
        const auto label=fitWidth(title,maxWidth);
        const int left=x+(grid::tileWidth-renderer_.getTextWidth(1,label.c_str()))/2;
        const auto clip=renderer_.getClipRect();
        renderer_.setClipRect(x+4,y+74,grid::tileWidth-8,17);
        const int textY=y+76+(14-renderer_.getLineHeight(1))/2;
        renderer_.drawText(1,left,textY,label.c_str());
        renderer_.setClipRect(clip[0],clip[1],clip[2],clip[3]);
      }
    }
  }
  void drawGridCovers() {
    const size_t start=books::grid::pageStart(selected_),folders=folderRows();
    for(int cell=0;cell<books::grid::pageSize && start+cell<rowCount();++cell) {
      const size_t row=start+cell;
      if(row<folders)continue;
      const size_t index=visible_[row-folders];
      const auto& cover=index==books_.size()?books::shelf_art::guideCover():gridSlot(index,start).cover;
      books::grid::drawCover(flowFrame_.data(),cover.valid()?cover:books::shelf_art::defaultCover(),books::grid::tile(cell));
    }
  }
  bool composeCoverFrame() {
    const bool info=libraryMenu_==LibraryMenu::Info;
    const bool home=!browsing_ && !optionsOpen_ && !onlineMode_ && !fontManager_ && !books_.empty();
    const bool catalog=detailsOpen() && !searchEditing_;
    if(!home && !info && !catalog)return false;
    const auto& cached=catalog?detailsCover_.image:displayedColorCover_;
    const auto& art=cached.valid()?cached:books::shelf_art::defaultCover();
    flowFrame_.resize(HalDisplay::PIXELS);
    if(!display_.composeColorFrame(flowFrame_.data(),flowFrame_.size()))return false;
    const int x=catalog?16:info?INFO_X:HOME_COVER_X;
    const int y=(catalog?80:info?INFO_Y:HOME_COVER_Y)-lift();
    const int width=catalog?books::OpdsCover::width:info?INFO_W:HOME_COVER_W;
    const int height=catalog?books::OpdsCover::height:info?INFO_H:HOME_COVER_H;
    books::grid::drawThumbnail(flowFrame_.data(),art,x,y,width,height);
    display_.composeOver(flowFrame_.data());
    return true;
  }
  // The settings' preview: the real covers, or plain ones where the library
  // has too few, in the shelf's own geometry.
  bool drawFlowPreview() {
    flowFrame_.resize(HalDisplay::PIXELS);
    if(!display_.composeColorFrame(flowFrame_.data(),flowFrame_.size()))return false;
    const uint32_t paper=flowFrame_[books::flow::top*HalDisplay::DISPLAY_WIDTH]&0xffffffu;
    std::array<int,9> rows{};
    for(int i=0;i<9;++i)rows[i]=int(std::lround(flowPosition_))+i-4;
    std::sort(rows.begin(),rows.end(),[&](int a,int b) {
      return std::abs(float(a)-flowPosition_)>std::abs(float(b)-flowPosition_);
    });
    for(const int row:rows) {
      if(std::abs(float(row)-flowPosition_)>=books::flow::reach)continue;
      const bool real=row>=0 && size_t(row)<visible_.size();
      books::flow::draw(flowFrame_.data(),real?flowCoverAt(size_t(row)):books::shelf_art::defaultCover(),
                        float(row)-flowPosition_,paper,flowLook_);
    }
    display_.composeOver(flowFrame_.data());
    return true;
  }
  void present() {
    paint();
    if(flowSettings_) {
      if(!drawFlowPreview() || !display_.presentColorFrame(flowFrame_.data(),flowFrame_.size()))
        display_.displayBuffer();
      return;
    }
    if(!flowActive() && !gridActive()) {
      flowMoving_=false;flowTouch_=false;flowPosition_=float(selected_);
      for(auto& slot:flowSlots_)slot={};
      if(composeCoverFrame() && display_.presentColorFrame(flowFrame_.data(),flowFrame_.size()))return;
      std::vector<uint32_t>().swap(flowFrame_);
      display_.displayBuffer();return;
    }
    if(!flowMoving_ && !flowTouch_)flowPosition_=float(selected_);
    if(gridActive()) {
      flowFrame_.resize(HalDisplay::PIXELS);
      if(display_.composeColorFrame(flowFrame_.data(),flowFrame_.size())) {
        drawGridCovers();
        display_.composeOver(flowFrame_.data());
        if(display_.presentColorFrame(flowFrame_.data(),flowFrame_.size()))return;
      }
      display_.displayBuffer();
      return;
    }
    flowFrame_.resize(HalDisplay::PIXELS);
    if(!display_.composeColorFrame(flowFrame_.data(),flowFrame_.size())) {display_.displayBuffer();return;}
    const uint32_t paper=flowFrame_[books::flow::top*HalDisplay::DISPLAY_WIDTH]&0xffffffu;
    std::array<size_t,8> rows{};
    size_t count=0;
    const int first=std::max(0,int(std::floor(flowPosition_-books::flow::reach)));
    for(size_t row=size_t(first);row<visible_.size()&&count<rows.size();++row) {
      if(float(row)-flowPosition_>=books::flow::reach)break;
      if(std::abs(float(row)-flowPosition_)<books::flow::reach)rows[count++]=row;
    }
    std::sort(rows.begin(),rows.begin()+count,[&](size_t a,size_t b){
      return std::abs(float(a)-flowPosition_)>std::abs(float(b)-flowPosition_);
    });
    for(size_t i=0;i<count;++i) {
      const size_t row=rows[i];
      books::flow::draw(flowFrame_.data(),flowCoverAt(row),float(row)-flowPosition_,paper,flowLook_);
    }
    display_.composeOver(flowFrame_.data());
    if(!display_.presentColorFrame(flowFrame_.data(),flowFrame_.size()))display_.displayBuffer();
  }
  void animationTick() {
    if(!animating())return;
    const auto now=ReaderClock::now();
    const float ms=std::chrono::duration<float,std::milli>(now-flowAt_).count();
    if(ms<16)return;
    flowAt_=now;
    const float target=float(flowTarget()),settle=flowLook_.settle();
    flowPosition_+=(target-flowPosition_)*(settle>0?1.f-std::exp(-ms/settle):1.f);
    if(std::abs(target-flowPosition_)<.015f) {
      flowPosition_=target;flowMoving_=false;
    }
    present();
  }
  bool savePgm(const std::string& out) {
    paint();
    if(out.size()>4 && out.compare(out.size()-4,4,".ppm")==0) {
      if(!(flowSettings_?drawFlowPreview():composeCoverFrame()))return false;
      FILE* f=std::fopen(out.c_str(),"wb");
      if(!f)return false;
      bool ok=std::fprintf(f,"P6\n375 320\n255\n")>0;
      for(const auto pixel:flowFrame_) {
        const unsigned char channels[]={uint8_t(pixel>>16),uint8_t(pixel>>8),uint8_t(pixel)};
        if(std::fwrite(channels,1,sizeof(channels),f)!=sizeof(channels)) {ok=false;break;}
      }
      return std::fclose(f)==0 && ok;
    }
    const uint8_t* pixels=display_.getFrameBuffer();
    std::FILE* f=std::fopen(out.c_str(),"wb");
    if(!f)return false;
    bool ok=std::fprintf(f,"P5\n375 320\n255\n")>0;
    for(int y=0;y<320 && ok;++y)
      for(int x=0;x<375;++x) {
        const unsigned char color=
          (pixels[y*47+x/8]&(0x80u>>(x&7)))?255:0;
        if(std::fwrite(&color,1,1,f)!=1) {ok=false;break;}
      }
    if(std::fclose(f)!=0)ok=false;
    return ok;
  }
};

// RD-01 go-to-percent dialog input, shared by the card app and the Books
// handoff reader. Returns true while the dialog stays open.
enum class PercentResult { Open, Cancelled, Moved, Failed };
PercentResult handlePercentInput(Reader& reader,books::LogicalAction action,
                                 const books::PhysicalEvent& event,int& percent) {
  const bool wheel=event.kind==books::PhysicalKind::WheelStep;
  if(action==books::LogicalAction::Back ||
     (event.kind==books::PhysicalKind::TouchUp && event.y<70))
    return PercentResult::Cancelled;
  if(action==books::LogicalAction::Previous || action==books::LogicalAction::Next) {
    const int step=wheel?1:10;
    percent=std::clamp(percent+(action==books::LogicalAction::Next?step:-step),0,100);
    reader.showPercentDialog(percent);
    return PercentResult::Open;
  }
  if(event.kind==books::PhysicalKind::TouchUp && event.y>=170 && event.y<=190) {
    percent=std::clamp((event.x-30)*100/315,0,100);
    reader.showPercentDialog(percent);
    return PercentResult::Open;
  }
  if(action==books::LogicalAction::Confirm || event.kind==books::PhysicalKind::TouchUp)
    return reader.goToBookPercent(percent)?PercentResult::Moved:PercentResult::Failed;
  return PercentResult::Open;
}
// RD-02 auto page turn. Called on every idle wake: arms the timer, turns the
// page when it is due, and returns the deadline to wait for (max() = none).
ReaderClock::time_point autoTurnTick(Reader& reader,bool allowed,ReaderClock::time_point& next) {
  const int seconds=reader.preferences().autoTurnSeconds;
  const auto none=ReaderClock::time_point::max();
  if(!allowed || seconds<=0){next=none;return none;}
  const auto now=ReaderClock::now();
  if(next==none){next=now+std::chrono::seconds(seconds);return next;}
  if(now<next)return next;
  if(reader.move(1,true)) {
    reader.present();
    next=ReaderClock::now()+std::chrono::seconds(seconds);
  } else if(reader.atBookEnd()) {
    next=none-std::chrono::hours(1);  // stop at the last page until input
  } else next=ReaderClock::now()+std::chrono::seconds(1);  // still laying out
  return next;
}

int runCardApp(const std::string& bookDir) {
  if(!installExitHandlers())return 5;
  SessionProfile profile;
  books::sweepFontPackStages();
  const auto* languagePack=books::menuLanguageFontPack(books::readSystemLanguage());
  const bool needsLanguageFont=languagePack && !menuLanguageFont.load(*languagePack);
  books::setUiEnglishFallback(needsLanguageFont);
  // Downloads cut off by a kill leave an unlocked .part each: remove them.
  if(const int stale=books::sweepStaleOpdsDownloads(bookDir))
    std::fprintf(stderr,"Books: removed %d interrupted download(s)\n",stale);
  std::vector<ShelfEntry> books=scanCardBooks(bookDir);
  if(interrupted)return 0;
  auto recent=books::loadRecentBooks();
  auto sortMode=books::ShelfSortMode::Title;
  books::sortShelfBooks(books,sortMode,recent);
  books::Q2SocketInput input;
  if(!input.open()) {
    std::fputs("Books card: cannot bind /tmp/q2-books.input.sock\n",stderr);
    return 5;
  }
  size_t selection=books::lastOpenedIndex(books,recent);
  std::unique_ptr<CardShelf> shelf(new CardShelf(books,selection,selection,sortMode,bookDir));
  if(!shelf->open())return 4;
  if(interrupted)return 0;
  if(needsLanguageFont) {
    shelf->setNotice("Downloading font...");
    shelf->present();
    std::string error;
    if(books::downloadFontPack(*languagePack,error) && menuLanguageFont.load(*languagePack)) {
      books::setUiEnglishFallback(false);
      shelf->loadShelfFonts();
    } else {
      std::fprintf(stderr,"Books language font %s: %s\n",languagePack->slug,
                   error.empty()?"Font unavailable":error.c_str());
    }
    if(interrupted)return 0;
    shelf->setNotice({});
  }
  shelf->present();
  books::Q2Controls controls(loadWheelSensitivity());
  std::unique_ptr<Reader> reader;
  bool readingUserGuide=false,readingFromGrid=false;
  CardShelf::BrowseContext readingContext;
  bool typeMenu=false;
  bool navigationMenu=false;
  bool linkMenu=false;
  bool selectionChoosing=false;
  bool selectionExtending=false;
  bool selectionActions=false;
  bool dictionaryOverlay=false;
  bool footnoteOverlay=false;
  bool percentDialog=false;
  bool syncDialog=false;
  int syncChoice=0;
  bool aboutShown=false;
  bool dictionaryList=false;
  int dictionarySelection=0;
  int percentValue=0;
  // RD-02 auto page turn: the next turn is due at this time; reset by input.
  auto nextAutoTurn=ReaderClock::time_point::max();
  std::string footnoteHref;
  int selectionAction=0;
  bool touchPressed=false;
  int touchStartX=0,touchStartY=0;
  std::chrono::steady_clock::time_point touchStartTime{};
  bool showingBookmarks=false;
  int navigationSelection=0;
  int typeSelection=0;
  auto nextBuildTick=std::chrono::steady_clock::now();
  auto nextStatusCheck=std::chrono::steady_clock::now();
  size_t nextShelfIndex=0,nextSeriesIndex=0;
  auto nextShelfIndexTick=std::chrono::steady_clock::now()+
      std::chrono::milliseconds(800);
  // A wheel datagram can carry several ticks (MappedEvent::repeat): play each as
  // its own step, before reading the next datagram.
  books::LogicalAction pendingAction=books::LogicalAction::None;
  int pendingRepeat=0;
  const auto pageShowing=[&] {
    return reader && !reader->searchOpen() && !reader->searchPreview() &&
        !typeMenu && !navigationMenu && !linkMenu && !selectionChoosing &&
        !selectionExtending && !selectionActions && !dictionaryOverlay &&
        !footnoteOverlay && !percentDialog && !syncDialog && !aboutShown && !dictionaryList;
  };
  // The reader only sees fully atomically renamed books. Rescan the bounded
  // library after a download or an upload, never while a .part is in flight.
  const auto showNewBook=[&](const std::string& path,const char* notice) {
    books=scanCardBooks(bookDir);
    books::sortShelfBooks(books,sortMode,recent);
    auto found=std::find_if(books.begin(),books.end(),
        [&](const ShelfEntry& entry){return entry.path==path;});
    selection=found==books.end()?0:
        static_cast<size_t>(found-books.begin());
    shelf.reset(new CardShelf(books,selection,selection,sortMode,bookDir));
    nextShelfIndex=nextSeriesIndex=0;
    if(!shelf->open())return false;
    shelf->enterBrowser();
    shelf->setNotice(notice);
    shelf->present();
    return true;
  };
  while(!interrupted) {
    if(reader) {
      reader->sampleReadingStatistics(pageShowing());
      reader->flushPosition(false);
    }
    books::PhysicalEvent event{};
    if(pendingRepeat==0 && !input.receive(event)) {
      const auto now=std::chrono::steady_clock::now();
      // Work only while idle on the bookshelf, not when reading or during
      // input handling. One bounded OPF/thumbnail attempt per idle tick;
      // never parse chapter pages or write an index on every wheel turn.
      if(!reader && shelf && shelf->animating())shelf->animationTick();
      if(!reader && shelf)shelf->receiverTick();
      const bool seriesScan=shelf && shelf->scanningSeries();
      auto& indexCursor=seriesScan?nextSeriesIndex:nextShelfIndex;
      const auto featured=shelf?shelf->featuredArtwork():std::nullopt;
      if(!reader && shelf && !shelf->animating() && !shelf->jumpOpen() &&
         !shelf->libraryInputBusy() && (featured || indexCursor<books.size()) && now>=nextShelfIndexTick) {
        if(seriesScan)while(indexCursor<books.size() && shelf->seriesIndexed(indexCursor))++indexCursor;
        // Books indexed in an earlier session only have their caches checked:
        // take as many of those as fit in a few ms, so an indexed library is
        // done in seconds and the card and CPU can then rest. The first book
        // that needs work ends the slice and keeps the slower pace.
        const auto sliceEnd=now+std::chrono::milliseconds(8);
        bool indexed=false,repaint=false;
        while(featured || indexCursor<books.size()) {
          const size_t index=featured?*featured:indexCursor++;
          if(!featured && seriesScan && shelf->seriesIndexed(index))continue;
          if(!seriesScan)shelf->markArtworkChecked(index);
          books::ShelfBookInfo info;
          const auto result=books::indexShelfBook(books[index].path,&info,!seriesScan);
          repaint=shelf->cacheSeries(index,info) || repaint;
          if(result.updated) {
            shelf->onIndexedBook(index);
            indexed=true;
            repaint=repaint || !seriesScan;
          }
          if(featured || indexed || ReaderClock::now()>=sliceEnd)break;
        }
        if(repaint)shelf->present();
        const bool quick=!featured && !indexed && ReaderClock::now()<sliceEnd+std::chrono::milliseconds(8);
        nextShelfIndexTick=ReaderClock::now()+std::chrono::milliseconds(seriesScan || quick?100:800);
      }
      if(reader && reader->searchOpen() && reader->searchRunning()) {
        reader->searchTick(&input);
        continue;
      }
      const bool canPrefetch=reader && !reader->searchOpen() && !reader->searchPreview() && !typeMenu && !navigationMenu && !linkMenu &&
          !selectionChoosing && !selectionActions && !dictionaryOverlay &&
          !footnoteOverlay && reader->needsPagePrefetch();
      if(canPrefetch && now>=nextBuildTick) {
        // Build only while idle, with no framebuffer refresh.
        (void)reader->buildNextPages(2);
        nextBuildTick=ReaderClock::now()+std::chrono::milliseconds(150);
      }
      const bool canAutoTurn=pageShowing();
      // Refresh the footer only when a page is visible without an overlay.
      if(canAutoTurn && now>=nextStatusCheck) {
        nextStatusCheck=now+std::chrono::seconds(1);
        if(reader->statusChanged())reader->present();
      }
      const auto beforeTurn=nextAutoTurn;
      const auto turnDue=reader?autoTurnTick(*reader,canAutoTurn,nextAutoTurn):
                                ReaderClock::time_point::max();
      if(reader && beforeTurn!=ReaderClock::time_point::max() && nextAutoTurn!=beforeTurn &&
         beforeTurn<=ReaderClock::now())continue;  // a page was turned: loop again
      auto deadline=reader?reader->nextPositionFlush():ReaderClock::time_point::max();
      deadline=std::min(deadline,turnDue);
      if(!reader && shelf && shelf->animating())deadline=std::min(deadline,ReaderClock::now()+std::chrono::milliseconds(16));
      if(!reader && shelf && !shelf->animating() && !shelf->jumpOpen() && !shelf->libraryInputBusy() && (featured || indexCursor<books.size()))deadline=std::min(deadline,nextShelfIndexTick);
      if(!reader && shelf && shelf->receiving())deadline=std::min(deadline,ReaderClock::now()+std::chrono::milliseconds(300));
      if(canPrefetch && reader->needsPagePrefetch())deadline=std::min(deadline,nextBuildTick);
      if(waitForReaderInput(input,deadline)<0) {
        std::fputs("Books: input socket poll failed\n",stderr);
        return 5;
      }
      continue;
    }
    if(interrupted)break;
    books::LogicalAction action;
    if(pendingRepeat>0) {
      --pendingRepeat;
      event=books::PhysicalEvent{};
      event.kind=books::PhysicalKind::WheelStep;
      action=pendingAction;
    } else {
      const auto mapped=controls.translate(event);
      action=mapped.action;
      if(mapped.repeat>1){pendingAction=mapped.action;pendingRepeat=mapped.repeat-1;}
    }
    nextShelfIndexTick=std::chrono::steady_clock::now()+
        std::chrono::milliseconds(shelf && shelf->scanningSeries()?100:800);
    nextBuildTick=std::chrono::steady_clock::now()+
                  std::chrono::milliseconds(300);
    nextAutoTurn=ReaderClock::time_point::max();  // any input restarts the interval
    if(reader) {
      if(pageShowing() && (action!=books::LogicalAction::None ||
          event.kind==books::PhysicalKind::TouchDown))reader->readingInteraction();
      if(reader->searchOpen()) {
        const auto result=reader->bookSearchInput(action,event);
        if(result==Reader::SearchInput::Book) {typeMenu=false;reader->present();}
        if(result==Reader::SearchInput::Close) {
          if(reader->searchPreview()) {
            (void)reader->restoreSearchOrigin();
            typeMenu=false;
          }
          if(typeMenu)reader->showTypographyMenu(typeSelection);
          else reader->present();
        }
        continue;
      }
      if(reader->handleSearchPreview(action,event))continue;
      if(syncDialog) {  // M4: which reading position to keep
        int pick=-1;
        if(action==books::LogicalAction::Back)pick=0;
        else if(action==books::LogicalAction::Next || action==books::LogicalAction::Previous) {
          syncChoice=std::clamp(syncChoice+(action==books::LogicalAction::Next?1:-1),0,2);
          reader->showSyncConflict(syncChoice);
          continue;
        } else if(action==books::LogicalAction::Confirm)pick=syncChoice;
        else if(event.kind==books::PhysicalKind::TouchUp)pick=reader->popupRowAt(event.x,event.y);
        if(pick<0)continue;
        syncDialog=false;
        const auto conflict=reader->syncConflict();
        reader->clearSyncConflict();
        bool moved=false;
        if(pick==1)moved=reader->applyRemoteProgress(conflict.remote);
        else if(pick==2)(void)reader->pushReadingSync(true);
        if(moved){typeMenu=false;reader->present();}
        else reader->showTypographyMenu(typeSelection);
        continue;
      }
      if(percentDialog) {
        const auto result=handlePercentInput(*reader,action,event,percentValue);
        if(result==PercentResult::Open)continue;
        percentDialog=false;
        if(result==PercentResult::Moved) {
          typeMenu=false;
          reader->present();
        } else reader->showTypographyMenu(typeSelection);
        continue;
      }
      if(footnoteOverlay) {
        if(action==books::LogicalAction::Back ||
           (event.kind==books::PhysicalKind::TouchUp && event.x<187)) {
          footnoteOverlay=false;
          reader->present();
        } else if(action==books::LogicalAction::Confirm ||
                  event.kind==books::PhysicalKind::TouchUp) {
          footnoteOverlay=false;
          const bool jumped=reader->followLink(footnoteHref);
          if(jumped) {
            linkMenu=false;typeMenu=false;reader->present();
          } else reader->present();
        }
        continue;
      }
      if(dictionaryOverlay) {
        if(action==books::LogicalAction::Next ||
           action==books::LogicalAction::Previous) {
          reader->showDictionaryDefinition(action==books::LogicalAction::Next?1:-1);
        } else if(action==books::LogicalAction::Back ||
           action==books::LogicalAction::Confirm ||
           event.kind==books::PhysicalKind::TouchUp) {
          dictionaryOverlay=false;
          selectionActions=true;
          reader->showTextSelectionMenu(selectionAction);
        }
        continue;
      }
      if(selectionActions) {
        if(action==books::LogicalAction::Back) {
          selectionActions=false;reader->discardSelection();reader->present();
        } else if(action==books::LogicalAction::Next ||
                  action==books::LogicalAction::Previous) {
          selectionAction=(selectionAction+
              (action==books::LogicalAction::Next?1:4))%5;
          reader->showTextSelectionMenu(selectionAction);
        } else if(action==books::LogicalAction::Confirm ||
                  event.kind==books::PhysicalKind::TouchUp) {
          if(event.kind==books::PhysicalKind::TouchUp) {
            const int row=reader->popupRowAt(event.x,event.y);
            if(row<0)continue;
            selectionAction=row;
          }
          if(selectionAction==1) {
            selectionActions=false;dictionaryOverlay=true;
            reader->showDictionaryDefinition();
          } else if(selectionAction==3) {
            const auto query=reader->selectedSearchText();
            selectionActions=false;reader->discardSelection();
            if(reader->startBookSearch(query))reader->showBookSearch();
            else reader->present();
          } else {
            if(selectionAction==0)(void)reader->saveSelectionHighlight();
            if(selectionAction==2)(void)reader->eraseSelectionHighlight();
            selectionActions=false;reader->discardSelection();reader->present();
          }
        }
        continue;
      }
      if(selectionChoosing) {
        if(action==books::LogicalAction::Back) {
          selectionChoosing=false;selectionExtending=false;
          reader->discardSelection();reader->present();
        } else if(action==books::LogicalAction::Next ||
                  action==books::LogicalAction::Previous) {
          (void)reader->stepSelection(
              action==books::LogicalAction::Next?1:-1,
              selectionExtending);
          reader->showSelectionPreview(selectionExtending);
        } else if(action==books::LogicalAction::Confirm) {
          if(!selectionExtending) {
            selectionExtending=true;
            reader->showSelectionPreview(true);
          } else {
            selectionChoosing=false;selectionExtending=false;
            selectionActions=true;selectionAction=0;
            reader->showTextSelectionMenu(0);
          }
        } else if(event.kind==books::PhysicalKind::TouchUp) {
          if(reader->selectTouchWord(event.x,event.y,selectionExtending))
            reader->showSelectionPreview(selectionExtending);
        }
        continue;
      }
      if(linkMenu) {
        const auto links=reader->pageLinks();
        const int count=static_cast<int>(links.size());
        if(action==books::LogicalAction::Back) {
          linkMenu=false;
          reader->showTypographyMenu(typeSelection);
        } else if(action==books::LogicalAction::Next ||
                  action==books::LogicalAction::Previous) {
          if(count)navigationSelection=std::clamp(
              navigationSelection+
              (action==books::LogicalAction::Next?1:-1),0,count-1);
          reader->showLinksMenu(navigationSelection);
        } else if(action==books::LogicalAction::Confirm ||
                  event.kind==books::PhysicalKind::TouchUp) {
          if(event.kind==books::PhysicalKind::TouchUp) {
            using L=books::MenuLayout;
            const int tapped=L::itemAt(L::first(navigationSelection,count),count,event.y);
            if(tapped<0)continue;
            navigationSelection=tapped;
          }
          if(count && navigationSelection<count &&
             reader->isFootnoteLink(links[navigationSelection])) {
            footnoteHref=links[navigationSelection];
            footnoteOverlay=true;
            reader->showFootnotePopup(footnoteHref);
          } else {
            const bool jumped=count && navigationSelection<count &&
                reader->followLink(links[navigationSelection]);
            if(jumped) {
              linkMenu=false;typeMenu=false;reader->present();
            } else reader->showLinksMenu(navigationSelection);
          }
        }
        continue;
      }
      if(navigationMenu) {
        const int count=static_cast<int>(showingBookmarks?
          reader->bookmarks().size():reader->chapterCount());
        if(action==books::LogicalAction::Back) {
          navigationMenu=false;
          reader->showTypographyMenu(typeSelection);
        } else if(action==books::LogicalAction::Next ||
                  action==books::LogicalAction::Previous) {
          if(count)navigationSelection=std::clamp(
            navigationSelection+(action==books::LogicalAction::Next?1:-1),
            0,count-1);
          reader->showNavigationMenu(showingBookmarks,navigationSelection);
        } else if(action==books::LogicalAction::Confirm ||
                  event.kind==books::PhysicalKind::TouchUp) {
          if(event.kind==books::PhysicalKind::TouchUp) {
            const int tapped=reader->navRowAt(showingBookmarks,navigationSelection,event.y);
            if(tapped<0)continue;  // the bar, the footer or below the list
            navigationSelection=tapped;
          }
          bool changed=false;
          if(count && showingBookmarks) {
            const auto marks=reader->bookmarks();
            if(navigationSelection<static_cast<int>(marks.size()))
              changed=reader->goToBookmark(marks[navigationSelection]);
          } else if(count)changed=reader->goToChapter(navigationSelection);
          if(changed) {
            navigationMenu=false;
            typeMenu=false;
            reader->present();
          } else reader->showNavigationMenu(showingBookmarks,navigationSelection);
        }
        continue;
      }
      if(typeMenu && dictionaryList) {
        const int count=reader->dictionaryCount();
        if(action==books::LogicalAction::Back) {
          dictionaryList=false;reader->showTypographyMenu(typeSelection);
        } else if((action==books::LogicalAction::Next || action==books::LogicalAction::Previous) && count) {
          dictionarySelection=(dictionarySelection+(action==books::LogicalAction::Next?1:count-1))%count;
          reader->showDictionaryList(dictionarySelection);
        } else if(action==books::LogicalAction::Confirm || event.kind==books::PhysicalKind::TouchUp) {
          if(event.kind==books::PhysicalKind::TouchUp) {
            using L=books::MenuLayout;
            if(event.y<L::barH()){dictionaryList=false;reader->showTypographyMenu(typeSelection);continue;}
            const int tapped=L::itemAt(L::first(dictionarySelection,count),count,event.y);
            if(tapped<0)continue;
            dictionarySelection=tapped;
          }
          (void)reader->toggleDictionary(dictionarySelection);
          reader->showDictionaryList(dictionarySelection);
        }
        continue;
      }
      if(typeMenu && aboutShown) {
        if(action==books::LogicalAction::Back || action==books::LogicalAction::Confirm ||
           action==books::LogicalAction::Next || action==books::LogicalAction::Previous ||
           event.kind==books::PhysicalKind::TouchUp) {
          aboutShown=false;reader->showTypographyMenu(typeSelection);
        }
        continue;
      }
      if(typeMenu) {
        if(action==books::LogicalAction::Back) {
          typeMenu=false;
          reader->present();
        } else if(action==books::LogicalAction::Previous ||
                  action==books::LogicalAction::Next) {
          typeSelection=(typeSelection+
              (action==books::LogicalAction::Next?1:kTypographyItems-1))%kTypographyItems;
          reader->showTypographyMenu(typeSelection);
        } else if(action==books::LogicalAction::Confirm ||
                  event.kind==books::PhysicalKind::TouchUp) {
          if(event.kind==books::PhysicalKind::TouchUp) {
            const int tapped=books::MenuLayout::itemAt(
                Reader::menuFirstRow(typeSelection,kTypographyItems),kTypographyItems,event.y);
            if(tapped<0)continue;  // the bar or the footer
            typeSelection=tapped;
          }
          if(typeSelection==19) {
            aboutShown=true;
            reader->showAbout();
            continue;
          }
          if(typeSelection==20) {
            dictionaryList=true;dictionarySelection=0;
            reader->showDictionaryList(0);
            continue;
          }
          if(typeSelection==23 || typeSelection==kPageWarmthItem || typeSelection==kSmoothTextItem || typeSelection==kTimeLeftItem) {
            (void)reader->adjustPreference(typeSelection);
            reader->showTypographyMenu(typeSelection);
            continue;
          }
          if(typeSelection==22) {reader->enterBookSearch();continue;}
          if(typeSelection==kHighlightSyncItem) {
            reader->announce("Syncing highlights...");
            reader->showTypographyMenu(typeSelection);
            (void)reader->syncHighlights();
            reader->showTypographyMenu(typeSelection);
            continue;
          }
          if(typeSelection==21) {
            (void)reader->exportNotes();
            reader->showTypographyMenu(typeSelection);
            continue;
          }
          if(typeSelection==18) {
            percentDialog=true;
            percentValue=reader->bookPercent();
            reader->showPercentDialog(percentValue);
            continue;
          } else if(typeSelection==16 || typeSelection==17) {
            (void)reader->adjustPreference(typeSelection);
          } else if(typeSelection==8) {
            (void)reader->rememberPage();
          } else if(typeSelection==14 || typeSelection==15) {
            reader->flushPosition();
            const bool done=typeSelection==14?reader->pushReadingSync():reader->pullReadingSync();
            if(reader->syncConflict().kind!=books::SyncConflict::None) {
              syncDialog=true;syncChoice=0;
              reader->showSyncConflict(syncChoice);
              continue;
            }
            if(done && typeSelection==15) {
              typeMenu=false;
              reader->present();
              continue;
            }
          } else if(typeSelection==11) {
            linkMenu=true;
            navigationSelection=0;
          } else if(typeSelection==13) {
            if(reader->beginTextSelection()) {
              selectionChoosing=true;selectionExtending=false;
              typeMenu=false;
              reader->showSelectionPreview();
              continue;
            }
          } else if(typeSelection==12) {
            if(reader->goBackFromLink()) {
              typeMenu=false;
              reader->present();
              continue;
            }
          } else if(typeSelection>=9) {
            showingBookmarks=typeSelection==9;
            navigationMenu=true;
            navigationSelection=showingBookmarks?0:reader->currentChapter();
          } else if(typeSelection>=2)(void)reader->adjustPreference(typeSelection);
          else {
            auto next=reader->typography();
            if(typeSelection==0) {
              next.family=books::nextInstalledTypographyFamily(next);
              next.size=books::nearestTypographySize(next);
            } else next.size=books::nextInstalledTypographySize(next);
            (void)reader->configureTypography(next);
          }
          if(navigationMenu)
            reader->showNavigationMenu(showingBookmarks,navigationSelection);
          else if(linkMenu)
            reader->showLinksMenu(navigationSelection);
          else reader->showTypographyMenu(typeSelection);
        }
        continue;
      }
      // Hold a word or drag between words to select text. Short taps retain
      // the existing link and left/right page controls. Q2 socket reports
      // touch down/move/up even though ordinary readers used only release.
      if(event.kind==books::PhysicalKind::TouchDown) {
        touchPressed=true;touchStartX=event.x;touchStartY=event.y;
        touchStartTime=std::chrono::steady_clock::now();
        continue;
      }
      if(event.kind==books::PhysicalKind::TouchUp && touchPressed) {
        touchPressed=false;
        const auto elapsed=std::chrono::steady_clock::now()-touchStartTime;
        const int dx=event.x-touchStartX,dy=event.y-touchStartY;
        const bool deliberate=elapsed>=std::chrono::milliseconds(450) ||
             dx*dx+dy*dy>=28*28;
        if(deliberate && touchStartY>=TOP && touchStartY<BOTTOM &&
           reader->selectTouchWord(touchStartX,touchStartY,false)) {
          (void)reader->selectTouchWord(event.x,event.y,true);
          selectionAction=0;selectionActions=true;
          reader->showTextSelectionMenu(0);
          continue;
        }
      }
      if(action==books::LogicalAction::Confirm ||
         (event.kind==books::PhysicalKind::TouchUp && event.y<45)) {
        typeMenu=true;
        typeSelection=0;
        reader->showTypographyMenu(typeSelection);
        continue;
      }
      if(action==books::LogicalAction::Back) {
        (void)reader->cacheShelfCover();
        reader.reset(); // close book/cache BEFORE reopening the card shelf
        books::sortShelfBooks(books,sortMode,recent);
        selection=books::lastOpenedIndex(books,recent);
        shelf.reset(new CardShelf(books,selection,selection,sortMode,bookDir));
        nextShelfIndex=nextSeriesIndex=0;
        if(!shelf->open())return 6;
        if(readingUserGuide || readingFromGrid || readingContext.filtered()) {
          shelf->restoreBrowseContext(readingContext);
          shelf->enterBrowser(readingUserGuide);
        }
        readingUserGuide=false;readingFromGrid=false;readingContext={};
        shelf->present();
        continue;
      }
      bool changed=false;
      if(action==books::LogicalAction::Next) changed=reader->move(1,true);
      if(action==books::LogicalAction::Previous)changed=reader->move(-1);
      if(event.kind==books::PhysicalKind::TouchUp) {
        const auto href=reader->touchedLink(event.x,event.y);
        if(!href.empty()) {
          if(reader->isFootnoteLink(href)) {
            footnoteHref=href;footnoteOverlay=true;
            reader->showFootnotePopup(href);
            continue;
          }
          changed=reader->followLink(href);
        } else changed=reader->move(event.x>=187?1:-1,true);
      }
      if(changed)reader->present();
      continue;
    }
    if(shelf->activityOpen()) {
      shelf->activityInput(action,event);continue;
    }
    if(shelf->fontManager()) {
      shelf->fontManagerInput(action,event);continue;
    }
    if(shelf->flowSettingsOpen()) {
      shelf->flowSettingsInput(action,event);continue;
    }
    if(shelf->onlineSearching() || shelf->fieldEditing()) {
      if(action==books::LogicalAction::Back)shelf->endSearch();
      else if(action==books::LogicalAction::Previous)(void)shelf->change(-1);
      else if(action==books::LogicalAction::Next)(void)shelf->change(1);
      else if(action==books::LogicalAction::Confirm)(void)shelf->applySearchChoice();
      else if(event.kind==books::PhysicalKind::TouchUp)(void)shelf->tap(event.x,event.y);
      if(shelf->takeSearchSubmit()) {
        shelf->setNotice("Searching...");
        shelf->present();
        (void)shelf->submitOnlineSearch();  // on failure the keyboard stays, with the reason
      }
      shelf->present();
      continue;
    }
    if(shelf->serverScreen()) {
      const bool touch=event.kind==books::PhysicalKind::TouchUp;
      const auto result=shelf->serverInput(action,event.x,event.y,touch);
      if(result==CardShelf::ServerAction::Open) {
        shelf->setNotice("Loading catalog...");
        shelf->present();
        (void)shelf->openServer();  // on failure the list stays, with the reason
      }
      if(result==CardShelf::ServerAction::SignIn) {
        shelf->setNotice("Signing in...");
        shelf->present();
        shelf->checkSyncAccount();
      }
      if(result==CardShelf::ServerAction::Receive)shelf->openReceiver();
      if(result==CardShelf::ServerAction::Received) {
        bool look=false;
        const std::string last=shelf->closeReceiver(&look);
        if(!last.empty() || (look && scanCardBooks(bookDir).size()!=books.size())) {
          if(!showNewBook(last,"Books received"))return 6;
          continue;
        }
      }
      if(result!=CardShelf::ServerAction::None)shelf->present();
      continue;
    }
    if(shelf->detailsOpen()) {
      const bool touch=event.kind==books::PhysicalKind::TouchUp;
      if(action==books::LogicalAction::Back || (touch && event.y<shelf->headH())) {
        shelf->closeDetails();shelf->present();continue;
      }
      if(action==books::LogicalAction::Next || action==books::LogicalAction::Previous) {
        if(shelf->change(action==books::LogicalAction::Next?1:-1))shelf->present();
        continue;
      }
      // OK, or a tap where "Download" is written.
      if(action!=books::LogicalAction::Confirm && !(touch && event.y>=shelf->actionY()))continue;
    }
    if(shelf->onlineMode()) {
      if(action==books::LogicalAction::Back) {
        shelf->returnFromOnline();
        shelf->present();continue;
      }
      if(action==books::LogicalAction::Next ||
         action==books::LogicalAction::Previous) {
        if(shelf->change(action==books::LogicalAction::Next?1:-1))
          shelf->present();
        continue;
      }
      if(event.kind==books::PhysicalKind::TouchUp && event.y<shelf->headH()) {
        shelf->returnFromOnline();shelf->present();continue;
      }
      bool activate=action==books::LogicalAction::Confirm;
      if(event.kind==books::PhysicalKind::TouchUp && !shelf->detailsOpen()) {
        shelf->onlineTouch(event.x,event.y);
        activate=true;
      }
      if(event.kind==books::PhysicalKind::TouchUp && shelf->detailsOpen())activate=true;
      if(!activate || (!shelf->detailsOpen() && !shelf->onlineHasSelection()))continue;
      const auto selected=shelf->detailsOpen()?shelf->detailsEntry():shelf->onlineEntry();
      if(selected.kind==books::OpdsEntry::Kind::Epub && !shelf->detailsOpen()) {
        shelf->setNotice("Loading...");
        shelf->present();
        shelf->openDetails(selected,bookDir);  // its cover, from the card or the server
        shelf->present();
        continue;
      }
      if(selected.kind==books::OpdsEntry::Kind::Search) {
        shelf->enterOnlineSearch();
        shelf->present();
        continue;
      }
      if(selected.kind==books::OpdsEntry::Kind::Catalog ||
         selected.kind==books::OpdsEntry::Kind::More) {
        shelf->setNotice("Loading catalog...");
        shelf->present();
        (void)shelf->loadOnlinePage(selected.href,true);
        shelf->present();
        continue;
      }
      shelf->setNotice("Downloading EPUB...");
      shelf->present();
      std::string saved,error;
      struct stat existing{};
      const std::string destination=books::opdsDestination(bookDir,selected);
      const bool already=!destination.empty() && ::lstat(destination.c_str(),&existing)==0;
      if(!books::opdsDownloadEpub(bookDir,selected,saved,error,shelf->server())) {
        shelf->setNotice(error.empty()?"Download failed":error);
        shelf->present();continue;
      }
      if(!showNewBook(saved,already?"Already on the card":"EPUB downloaded to Books/Online"))return 6;
      continue;
    }
    if(shelf->searching()) {
      if(action==books::LogicalAction::Back)
        shelf->endSearch();
      else if(action==books::LogicalAction::Previous)
        (void)shelf->change(-1);
      else if(action==books::LogicalAction::Next)
        (void)shelf->change(1);
      else if(action==books::LogicalAction::Confirm)
        (void)shelf->applySearchChoice();
      else if(event.kind==books::PhysicalKind::TouchUp)
        (void)shelf->tap(event.x,event.y);
      shelf->present();
      continue;
    }
    if(shelf->libraryMenuOpen()) {
      if(action==books::LogicalAction::None || action==books::LogicalAction::TouchPress ||
         action==books::LogicalAction::TouchMove)continue;
      const bool open=shelf->libraryInput(action,event);
      shelf->present();
      if(!open)continue;
      action=books::LogicalAction::Confirm;
      event={};
    }
    if(shelf->recentInput(action,event)) {shelf->present();continue;}
    if(shelf->jumpOpen()) {
      const size_t steps=1+pendingRepeat;
      pendingRepeat=0;
      if(shelf->jumpInput(action,event,steps))shelf->present();
      continue;
    }
    if(!shelf->searching() && shelf->jumpShortcut(action,event)) {shelf->present();continue;}
    if(shelf->optionsOpen() && (action==books::LogicalAction::Back ||
       (event.kind==books::PhysicalKind::TouchUp && event.y<shelf->headH()))) {
      shelf->closeOptions();
      shelf->present();
      continue;
    }
    if(action==books::LogicalAction::Back) {
      if(shelf->browsing() && shelf->folderUp()) {shelf->present();continue;}
      if(shelf->browsing()) {shelf->goHome();shelf->present();continue;}
      break;
    }
    if(shelf->flowTouchEvent(event) || shelf->gridTouchEvent(event))continue;
    if(action==books::LogicalAction::Previous || action==books::LogicalAction::Next) {
      // Take a fast spin's queued ticks together and paint where it ends: a
      // paint per tick fell behind the wheel.
      bool changed=false;
      for(int steps=1+pendingRepeat;steps>0;--steps)
        changed=shelf->change(action==books::LogicalAction::Next?1:-1) || changed;
      pendingRepeat=0;
      if(changed)shelf->present();
    }
    bool activate=action==books::LogicalAction::Confirm;
    if(event.kind==books::PhysicalKind::TouchUp)activate=shelf->tap(event.x,event.y);
    if(!activate) {if(event.kind==books::PhysicalKind::TouchUp && (shelf->animating() || shelf->gridActive()))shelf->present();continue;}
    if(shelf->jumpOpen() || shelf->onlineMode() || shelf->libraryMenuOpen()) {shelf->present();continue;}
    if(shelf->optionsChosen()) {shelf->enterOptions();shelf->present();continue;}
    if(shelf->viewChosen()) {shelf->toggleView();shelf->present();continue;}
    if(shelf->flowSettingsChosen()) {shelf->enterFlowSettings();shelf->present();continue;}
    if(shelf->fontsChosen()) {shelf->enterFontManager();shelf->present();continue;}
    if(shelf->activityChosen()) {shelf->enterActivity();shelf->present();continue;}
    if(shelf->searching()) {shelf->present();continue;}
    if(shelf->onlineChosen()) {
      (void)shelf->enterOnline();
      shelf->present();
      continue;
    }
    if(shelf->sortChosen()) {
      const auto context=shelf->browseContext();
      sortMode=sortMode==books::ShelfSortMode::Title?
          books::ShelfSortMode::Recent:
          (sortMode==books::ShelfSortMode::Recent?
          books::ShelfSortMode::RecentlyAdded:
          sortMode==books::ShelfSortMode::RecentlyAdded?
          books::ShelfSortMode::Folders:books::ShelfSortMode::Title);
      books::sortShelfBooks(books,sortMode,recent);
      selection=books::lastOpenedIndex(books,recent);
      shelf.reset(new CardShelf(books,selection,selection,sortMode,bookDir));
      nextShelfIndex=nextSeriesIndex=0;
      if(!shelf->open())return 6;
      shelf->restoreBrowseContext(context);
      shelf->enterOptions();
      shelf->present();
      continue;
    }
    if(shelf->browseChosen()) {
      shelf->enterBrowser(!shelf->hasBrowsed());
      shelf->present();
      continue;
    }
    if(!shelf->hasBookRow() && !shelf->folderSelected() && !shelf->guideSelected())continue;
    if(shelf->folderSelected()) {shelf->openSelectedFolder();shelf->present();continue;}
    const bool userGuide=shelf->guideSelected();
    std::string chosen;
    if(userGuide) {
      shelf->setNotice(books::userGuideCurrent(books::userGuidePath(),books::installedQ2PodVersion())?
          "Opening userguide...":"Checking userguide...");
      shelf->present();
      std::string error;
      // Smart Wi-Fi may have the radio off, and a full-screen app can't wake
      // it: with no link the last download opens at once, with no attempt to
      // connect, and the check waits for an open with Wi-Fi on.
      chosen=books::openUserGuide(error,[](const books::HttpSink& sink,const std::string& etag) {
        return books::localNetworkAddress().empty()?books::HttpResponse{0,0,books::userGuideNoLink}:
            books::downloadUserGuideEpub(sink,etag);
      });
      if(interrupted)break;
      if(chosen.empty()) {
        shelf->setNotice(error);
        shelf->present();
        continue;
      }
      if(!error.empty())
        std::fprintf(stderr,"Books: %s, opening cached userguide\n",error.c_str());
    } else {
      selection=shelf->selected();
      chosen=shelf->bookPath();
      shelf->setNotice(books::isHtmlFilename(chosen)?"Opening HTML...":books::isMarkdownFilename(chosen)?"Opening Markdown...":books::isMobiFilename(chosen)?"Opening MOBI/PRC...":"Opening book...");
      shelf->present();
    }
    const bool importingMobi=books::isMobiFilename(chosen);
    const bool wasBrowsing=shelf->browsing();
    readingFromGrid=shelf->gridActive();
    readingContext=shelf->browseContext();
    // Unlike CLI tests, the on-device library holds decoded cover-flow
    // artwork and font caches. Release them before a MOBI import allocates
    // book text, XHTML and image buffers. Keep the previous screen painted.
    if(importingMobi)shelf.reset();
    auto next=std::make_unique<Reader>(chosen);
    const bool opened=next->open(true);
    if(interrupted)break;
    if(!opened) {
      const auto error=next->openError();
      next.reset(); // release failed reader resources before repainting Home
      if(!shelf){
        shelf=std::make_unique<CardShelf>(books,selection,selection,sortMode,bookDir);
        nextShelfIndex=nextSeriesIndex=0;
        if(!shelf->open())return 6;
        shelf->restoreBrowseContext(readingContext);
        if(wasBrowsing)shelf->enterBrowser();
      }
      shelf->setNotice(userGuide?"Cannot read userguide":
          books::isHtmlFilename(chosen)?"Cannot read this HTML file":importingMobi?(error.empty()?"MOBI open failed":error):"Cannot read this book");
      shelf->present();
    } else {
      shelf.reset();
      reader=std::move(next);
      reader->present();
      readingUserGuide=userGuide;
      if(!userGuide) {
        reader->startReadingStatistics();
        // Continue Reading tracks the real books on the card.
        (void)books::saveShelfDetails(chosen,reader->shelfDetails());
        if(books::recordRecentBook(chosen))
          recent=books::loadRecentBooks();
      }
    }
  }
  return 0;
}

void usage() {
  std::fputs(
    "Usage:\n"
    "  books-reader --validate <book.epub>       (no framebuffer)\n"
    "  books-reader --walk <book.epub>           (test pagination)\n"
    "  books-reader --bench <book.epub>          (latency & memory)\n"
    "  books-reader --list-books <directory>     (card scanner test)\n"
    "  books-reader --test-page-links <book.epub> (real link regression)\n"
    "  books-reader --test-progress <book>         (go-to-percent regression)\n"
    "  books-reader --define <word>               (dictionary lookup)\n"
    "  books-reader --index-book <book.epub>     (OPF/cover index test)\n"
    "  books-reader --card-preview <dir> <out.pgm> (menu raster test)\n"
    "  books-reader --card-search-preview <dir> <out.pgm> (search UI test)\n"
    "  books-reader (no args)                    (Q2 card app)\n"
    "  books-reader --render <book.epub> <page.pgm> (no framebuffer)\n"
    "  books-reader <book.epub>                  (Q2 Pod Books handoff)\n"
    "On Q2, only run interactively after Q2 Pod yields /dev/fb0.\n",stderr);
}
} // namespace

int main(int argc,char** argv) {
  // Menus follow Q2 Pod's language; a translation the menu font can't draw
  // stays English rather than showing boxes.
  books::setUiGlyphCheck([](uint32_t cp) {
    // Q2 Pod's own faces (CJK in stock default.ttf, Thai in a language
    // pack's font), else the built-in menu font.
    books::UiText::instance().setThemeFace(books::uiTextFace());
    if(books::UiText::instance().has(cp))return true;
    static const EpdFont menuFont(&notosans_12_regular);
    return menuFont.hasCodepoint(cp) || menuLanguageFont.has(cp);
  });
  books::httpAbortFlag=&interrupted;  // SIGTERM stops a running transfer
  bookslayout::layoutAbortFlag=&interrupted;  // and an overlong word's layout
  // Bring the user's files over from the app's former folder, once, before
  // anything reads state (not when a test points the state off the card).
  // The card launcher always sets BOOKS_STATE_DIR to the app folder, so a
  // folder on the card still counts.
  const char* stateOverride=std::getenv("BOOKS_STATE_DIR");
  const bool hasOverride=stateOverride && *stateOverride;
  const bool onCard=!hasOverride || std::strncmp(stateOverride,"/mnt/mmc/",9)==0;
  const std::string stateDir=hasOverride?std::string(stateOverride):std::string(books::appDir());
  if(argc==2 && (std::strcmp(argv[1],"--version")==0 || std::strcmp(argv[1],"--about")==0)) {
    std::printf("Books %s\n%s\n",BOOKS_VERSION,books::kAboutText);
    return 0;
  }
  // Card apps start with NO book argument; the on-device picker owns launch.
  if(argc==1) {
    if(onCard)(void)books::migrateLegacyState(books::kLegacyStateDir,stateDir);
    return runCardApp("/mnt/mmc/Books");
  }
#ifndef BOOKS_Q2_RUNTIME
  if(argc==3 && std::strcmp(argv[1],"--test-reading-statistics")==0) {
    char dir[]="/tmp/books-reader-statistics-XXXXXX";
    if(!mkdtemp(dir))return 1;
    struct Cleanup {
      const char* dir;
      ~Cleanup() {std::error_code error;std::filesystem::remove_all(dir,error);}
    } cleanup{dir};
    if(setenv("BOOKS_STATE_DIR",dir,1)!=0)return 1;
    const auto sample=books::readingSample();
    const auto step=[&](Reader& reader,int offset,bool visible) {
      reader.sampleReadingStatistics(visible,
          {sample.steady+offset,sample.boot+offset,sample.wall+offset});
    };
    {
      Reader reader(argv[2]);
      if(!reader.open(true))return 2;
      reader.startReadingStatistics();
      reader.present();
      step(reader,0,true);
      step(reader,2,true);
      if(!reader.move(1,true) || !reader.move(-1,true))return 3;
      step(reader,2,false);
      step(reader,5,false);
      step(reader,5,true);
      step(reader,7,true);
      if(!reader.move(1,true))return 4;  // same content; one page credit
      reader.present();
      step(reader,7,true);
      step(reader,9,true);
      if(!reader.move(1,true))return 5;
    }
    const auto totals=books::ReadingStatistics().totals(books::readingDay(sample.wall+9),2);
    return totals.pages==2 && totals.seconds==6 && totals.completed==0?0:6;
  }
  if(argc==4 && std::strcmp(argv[1],"--test-library-roadmap")==0) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    const std::vector<ShelfEntry> shelfBooks={{argv[2],"First",0,0},{argv[3],"Second",0,0}};
    if(!books::recordRecentBook(argv[2]) || !books::recordRecentBook(argv[3]))return 1;
    CardShelf shelf(shelfBooks);
    if(!shelf.open() || shelf.bookPath()!=argv[3])return 2;
    // Home wheel navigation remains vertical until Centre activates the carousel.
    if(shelf.recentInput(A::Next,{K::KeyUp,173}) || shelf.bookPath()!=argv[3])return 2;
    if(!shelf.change(-1) || !shelf.recentInput(A::Confirm,{}) ||
       !shelf.recentInput(A::Next,{K::WheelStep,0}) || shelf.bookPath()!=argv[2] ||
       !shelf.recentInput(A::Back,{}) || shelf.recentInput(A::Previous,{K::WheelStep,0}) ||
       !shelf.change(1) || !shelf.change(-1) || !shelf.recentInput(A::Confirm,{}) ||
       !shelf.recentInput(A::Previous,{K::WheelStep,0}) || shelf.bookPath()!=argv[3] ||
       shelf.recentInput(A::Confirm,{}) || !shelf.change(-1))return 2;
    if(shelf.tap(340,115) || shelf.bookPath()!=argv[2])return 2;
    if(!shelf.recentInput(A::Previous,{K::WheelStep,0}) || shelf.bookPath()!=argv[3])return 2;
    if(!shelf.recentInput(A::Next,{K::WheelStep,0}) || shelf.bookPath()!=argv[2])return 2;
    if(!shelf.recentInput(A::Back,{}) || shelf.recentInput(A::Next,{K::WheelStep,0}))return 2;
    if(!shelf.tap(90,115) || shelf.bookPath()!=argv[2])return 2;
    if(books::loadRecentBooks().front()!=argv[3])return 2;
    shelf.enterBrowser(true);
    if(!shelf.change(1) || shelf.bookPath()!=argv[2] ||
       !shelf.tap(310,61) || !shelf.libraryMenuOpen() || shelf.flowActive() || shelf.gridActive())return 3;
    const auto tap=[&](int x,int y){return shelf.libraryInput(A::TouchRelease,{K::TouchUp,0,x,y});};
    (void)tap(300,283);
    (void)tap(22,95);
    if(!shelf.libraryInput(A::Confirm,{}) || shelf.libraryMenuOpen())return 4;
    if(!shelf.tap(310,61))return 5;
    (void)tap(300,283);
    (void)tap(22,135);
    if(!books::loadCollections().favorites.count(argv[2]))return 6;
    (void)tap(45,283);
    (void)tap(22,85);
    if(!shelf.browseContext().favorites || shelf.bookPath()!=argv[2])return 7;
    if(!shelf.tap(310,61))return 8;
    (void)tap(22,231);
    if(shelf.browseContext().filtered())return 9;
    for(size_t i=0;i<shelfBooks.size();++i) {
      books::ShelfBookInfo info;
      if(!books::loadShelfBookInfo(shelfBooks[i].path,info))return 10;
      (void)shelf.cacheSeries(i,info);
    }
    if(!shelf.tap(310,61))return 10;
    (void)tap(22,179);
    (void)tap(22,85);
    if(shelf.browseContext().series.empty() || shelf.bookPath()!=argv[3] ||
       !shelf.change(1) || shelf.bookPath()!=argv[2])return 11;
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-local-book-info")==0) {
    books::ShelfBookInfo info;
    (void)books::indexShelfBook(argv[2],&info);
    if(!books::loadShelfBookInfo(argv[2],info))return 1;
    std::printf("title=%s\nauthor=%s\npublisher=%s\nlang=%s\nidentifier=%s\ndescription=%s\nseries=%s\nvolume=%g\n",
        info.title.c_str(),info.author.c_str(),info.publisher.c_str(),info.language.c_str(),
        info.identifier.c_str(),info.description.c_str(),info.series.c_str(),
        static_cast<double>(info.volume.value_or(-1.f)));
    return 0;
  }
#endif
  // Keep import search and resume regressions available to the Q2 MIPS/QEMU suite.
  if(argc==3 && std::strcmp(argv[1],"--test-reading-resume")==0) {
    books::ReadingPosition expected;
    {
      Reader reader(argv[2]);
      if(!reader.open(true) || !reader.goToChapter(1) || !reader.rememberPage())return 1;
      expected=reader.currentPosition();
      if(expected.spine<=0)return 2;
    }
    Reader reopened(argv[2]);
    if(!reopened.open(true))return 3;
    const auto actual=reopened.currentPosition();
    return expected.spine==actual.spine && expected.page==actual.page &&
           expected.textOffset==actual.textOffset ? 0 : 4;
  }
  if(argc==4 && std::strcmp(argv[1],"--test-book-search")==0) {
    Reader reader(argv[2]);
    if(!reader.open() || !reader.startBookSearch(argv[3]))return 1;
    const auto original=reader.currentPosition();
    while(reader.searchRunning())reader.searchTick();
    size_t count=reader.searchMatchCount();
    if(count && (!reader.goToSearchMatch(0) || !reader.searchPreview() || !reader.restoreSearchOrigin()))return 2;
    const auto restored=reader.currentPosition();
    if(original.spine!=restored.spine || original.page!=restored.page || original.textOffset!=restored.textOffset)return 3;
    while(reader.loadMoreSearchMatches()) {
      while(reader.searchRunning())reader.searchTick();
      count+=reader.searchMatchCount();
    }
    std::printf("matches=%zu\n",count);
    return 0;
  }
#ifndef BOOKS_Q2_RUNTIME
  if(argc==4 && std::strcmp(argv[1],"--test-book-font")==0) {
    Reader reader(argv[2]);
    if(!reader.open() || !reader.savePgm(argv[3]))return 1;
    std::printf("publisher-font=%d\n",int(reader.publisherFontActive()));
    return 0;
  }
  if(argc==2 && std::strcmp(argv[1],"--test-shelf-jump")==0) {
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    char state[]="/tmp/books-jump-test-XXXXXX";
    if(!mkdtemp(state) || setenv("BOOKS_STATE_DIR",state,1)!=0)return 1;
    const std::string setting=std::string(state)+"/library-view.conf";
    struct Cleanup {
      const std::string& setting;
      const char* state;
      ~Cleanup(){unlink(setting.c_str());rmdir(state);}
    } cleanup{setting,state};
    std::vector<ShelfEntry> collection={
      {"/Books/3.epub","３ books"},{"/Books/AP.epub","Ánh"},
      {"/Books/D.epub","Đà Lạt"},{"/Books/H.epub","漢字"}};
    books::sortShelfBooks(collection,books::ShelfSortMode::Title,{});
    for(int mode=0;mode<3;++mode) {
      CardShelf shelf(collection);
      for(int turn=0;turn<mode;++turn)shelf.toggleView();
      if(!shelf.open())return 2;
      shelf.enterBrowser(true);
      if(shelf.flowActive()!=(mode==0) || shelf.gridActive()!=(mode==2))return 8;
      if(!shelf.tap(247,55) || !shelf.jumpOpen() || !shelf.jumpInput(A::Next,{},2) ||
         !shelf.jumpInput(A::Confirm,{}) || shelf.bookPath()!="/Books/D.epub")return 3;
      if(!shelf.enterJump() || !shelf.jumpInput(A::Next,{},64) ||
         shelf.jumpInput(A::Next,{},64) || !shelf.jumpInput(A::Back,{}) ||
         shelf.bookPath()!="/Books/D.epub")return 4;
      if(!shelf.enterJump() || !shelf.jumpInput(A::None,{K::TouchUp,0,14,125}) ||
         shelf.bookPath()!="/Books/H.epub")return 5;
      if(!shelf.tap(170,55) || !shelf.searching() ||
         !shelf.tap(110,116) || !shelf.tap(110,116))return 6;
      shelf.endSearch();
      if(!shelf.enterJump() || shelf.jumpInput(A::Next,{},64) ||
         !shelf.jumpInput(A::Confirm,{}) || shelf.bookPath()!="/Books/3.epub")return 7;
      unlink(setting.c_str());
    }
    std::vector<ShelfEntry> large;
    for(int i=0;i<4000;++i) {
      const std::string name=std::string(1,char('A'+i%26))+" "+std::to_string(i);
      large.push_back({"/Books/"+name+".epub",name});
    }
    books::sortShelfBooks(large,books::ShelfSortMode::Title,{});
    CardShelf big(large);
    if(!big.open())return 9;
    big.enterBrowser(true);
    if(!big.enterJump() || !big.jumpInput(A::None,{K::TouchUp,0,310,281}) ||
       !big.jumpInput(A::None,{K::TouchUp,0,14,80}) ||
       big.bookPath().find("/Books/M ")!=0)return 10;
    const std::vector<ShelfEntry> nested={{"/Books/Álbum/a.epub","a"},{"/Books/Z/a.epub","a"}};
    CardShelf folders(nested,0,0,books::ShelfSortMode::Folders,"/Books");
    if(!folders.open())return 11;
    folders.enterBrowser(true);
    if(!folders.folderUp())return 12;
    if(!folders.enterJump() || !folders.jumpInput(A::Next,{},64) ||
       !folders.jumpInput(A::Confirm,{}) || !folders.folderSelected())return 13;
    folders.openSelectedFolder();
    if(!folders.enterJump() || !folders.jumpInput(A::Confirm,{}) ||
       folders.bookPath()!="/Books/Z/a.epub")return 14;
    return 0;
  }
  if(argc==2 && std::strcmp(argv[1],"--test-shelf-options")==0) {
    const std::vector<ShelfEntry> empty;
    CardShelf shelf(empty);
    if(!shelf.open() || !shelf.browseChosen() || shelf.change(-1) ||
       !shelf.change(1) || !shelf.optionsChosen())return 1;
    if(!shelf.tap(28,250) || !shelf.optionsChosen())return 2;
    shelf.enterOptions();
    if(!shelf.optionsOpen() || !shelf.sortChosen() || shelf.browseChosen() ||
       shelf.change(-1))return 3;
    if(!shelf.change(1) || !shelf.viewChosen() ||
       !shelf.tap(28,178) || !shelf.flowSettingsChosen())return 4;
    shelf.enterFlowSettings();
    if(!shelf.flowSettingsOpen())return 16;
    shelf.flowSettingsInput(books::LogicalAction::Back,{});
    if(shelf.flowSettingsOpen() || !shelf.optionsOpen() || !shelf.change(1) || !shelf.fontsChosen())return 17;
    shelf.enterFontManager();
    shelf.fontManagerInput(books::LogicalAction::Back,{});
    if(shelf.fontManager() || !shelf.optionsOpen() || !shelf.fontsChosen())return 5;
    if(!shelf.change(1) || !shelf.onlineChosen() ||
       !shelf.enterOnline() || !shelf.serverScreen() || shelf.optionsOpen())return 6;
    if(shelf.serverInput(books::LogicalAction::Back,0,0,false)!=CardShelf::ServerAction::Redraw ||
       !shelf.optionsOpen() || !shelf.onlineChosen() || shelf.onlineMode())return 7;
    using A=books::LogicalAction;
    using K=books::PhysicalKind;
    if(!shelf.change(1) || !shelf.activityChosen())return 8;
    shelf.enterActivity();
    if(!shelf.activityOpen())return 9;
    shelf.activityInput(A::Confirm,{});
    shelf.activityInput(A::Back,{});
    if(!shelf.activityOpen())return 10;
    shelf.activityInput(A::Back,{});
    if(shelf.activityOpen() || !shelf.optionsOpen())return 11;
    if(!shelf.tap(28,178) || !shelf.activityChosen() || shelf.change(1))return 12;
    shelf.enterActivity();
    shelf.activityInput(A::TouchRelease,{K::TouchUp,0,120,55});
    if(shelf.activityOpen() || !shelf.optionsOpen())return 13;
    (void)shelf.tap(150,285);
    if(!shelf.sortChosen())return 14;
    shelf.closeOptions();
    if(shelf.optionsOpen() || !shelf.optionsChosen() || shelf.change(1) ||
       shelf.tap(28,270) || !shelf.tap(28,220) || !shelf.browseChosen())return 15;
    return 0;
  }
  if(argc==2 && std::strcmp(argv[1],"--test-grid-shelf")==0) {
    namespace grid=books::grid;
    char state[]="/tmp/books-grid-test-XXXXXX";
    if(!mkdtemp(state) || setenv("BOOKS_STATE_DIR",state,1)!=0)return 1;
    const std::string setting=std::string(state)+"/library-view.conf";
    struct Cleanup {
      const std::string& setting;
      const char* state;
      ~Cleanup(){unlink(setting.c_str());rmdir(state);}
    } cleanup{setting,state};
    const auto [x,y]=grid::tile(1);
    const std::vector<ShelfEntry> empty;
    CardShelf emptyShelf(empty);
    emptyShelf.toggleView();
    emptyShelf.toggleView();
    emptyShelf.enterBrowser(true);
    if(!emptyShelf.open() || !emptyShelf.gridActive() || !emptyShelf.guideSelected() ||
       emptyShelf.change(1) || emptyShelf.tap(x+1,y+1))return 2;
    const auto& guideCover=emptyShelf.flowCoverAt(0);
    if(!guideCover.valid() || &guideCover!=&books::shelf_art::guideCover())return 11;

    std::vector<ShelfEntry> books;
    for(int i=0;i<4000;++i)books.push_back({"/Books/"+std::to_string(i)+".epub","Book"});
    CardShelf shelf(books);
    shelf.enterBrowser(true);
    if(!shelf.open() || !shelf.gridActive() || shelf.tap(x+1,y+1) ||
       shelf.bookPath()!=books[0].path || !shelf.tap(x+1,y+1))return 3;
    const auto& missingCover=shelf.flowCoverAt(1);
    if(!missingCover.valid() || &missingCover!=&books::shelf_art::defaultCover())return 12;
    for(int i=0;i<grid::pageSize;++i)if(!shelf.change(1))return 4;
    if(shelf.bookPath()!=books[grid::pageSize].path)return 5;
    using K=books::PhysicalKind;
    if(!shelf.gridTouchEvent({K::TouchDown,0,x+1,y+1}) ||
       !shelf.gridTouchEvent({K::TouchUp,0,x+1,y+40}) || shelf.bookPath()!=books[0].path)
      return 10;
    shelf.goHome();
    shelf.toggleView();
    shelf.enterBrowser();
    if(shelf.gridActive() || shelf.bookPath()!=books[0].path)return 6;

    const std::vector<ShelfEntry> nested{{"/Books/Z.epub","Root"},{"/Books/A/Book.epub","Nested"}};
    CardShelf folders(nested,0,0,books::ShelfSortMode::Folders,"/Books");
    folders.toggleView();
    folders.toggleView();
    folders.enterBrowser();
    if(!folders.gridActive() || !folders.change(-1) || !folders.change(-1) ||
       !folders.folderSelected())return 7;
    folders.openSelectedFolder();
    if(!folders.guideSelected() || !folders.folderUp() || !folders.folderSelected())return 8;

    std::vector<uint32_t> frame(HalDisplay::PIXELS,0);
    books::FlowCover art{2,1,{0xf800,0x001f}};
    const auto first=grid::tile(0);
    grid::drawCover(frame.data(),art,first);
    if(frame[size_t(first.y+32)*HalDisplay::DISPLAY_WIDTH+first.x+22]!=0xffff0000u ||
       frame[size_t(first.y+32)*HalDisplay::DISPLAY_WIDTH+first.x+87]!=0xff0000ffu ||
       frame[size_t(first.y+5)*HalDisplay::DISPLAY_WIDTH+first.x+22]!=0)return 9;
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-color-jpeg")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 1;
    for(int pages=0;pages<16;++pages) {
      std::vector<uint32_t> frame;
      reader.render();
      if(reader.composeReadingColor(frame)) {
        const auto jpegYellow=[](uint32_t p) {
          return ((p>>16)&255u)>(p&255u)+35u && ((p>>8)&255u)>(p&255u)+35u;
        };
        if(!std::any_of(frame.begin(),frame.end(),jpegYellow))return 2;
        reader.render();  // the same JPEG is still shown on a raster-cache hit
        return reader.composeReadingColor(frame) &&
            std::any_of(frame.begin(),frame.end(),jpegYellow)?0:3;
      }
      if(!reader.move(1))break;
    }
    return 4;
  }
  if(argc==2 && std::strcmp(argv[1],"--test-user-guide-shelf")==0) {
    const std::vector<ShelfEntry> empty;
    CardShelf emptyShelf(empty);
    emptyShelf.enterBrowser(true);
    if(!emptyShelf.guideSelected() || emptyShelf.change(1))return 1;

    const std::vector<ShelfEntry> books{{"/Books/Novel.epub","Novel"}};
    CardShelf shelf(books);
    if(!shelf.open() || shelf.guideSelected())return 2;
    shelf.enterBrowser(true);
    if(!shelf.guideSelected() || !shelf.change(1) || shelf.guideSelected() ||
       shelf.bookPath()!=books.front().path)return 3;
    if(!shelf.change(-1) || !shelf.guideSelected())return 4;
    return 0;
  }
  if(argc==2 && std::strcmp(argv[1],"--test-font-pack-sha")==0) {
    const auto* chinese=books::menuLanguageFontPack("zh_CN");
    const auto* hindi=books::menuLanguageFontPack("hi");
    if(!chinese || std::strcmp(chinese->slug,"cjk")!=0 ||
       chinese!=books::menuLanguageFontPack("zh_HK") ||
       !hindi || std::strcmp(hindi->slug,"devanagari")!=0 ||
       hindi!=books::menuLanguageFontPack("hi_IN") ||
       books::menuLanguageFontPack("en") || books::menuLanguageFontPack("vi") ||
       books::menuLanguageFontPack("ru"))return 7;
    books::FontPackSha256 sha;
    if(sha.hexDigest()!="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")return 1;
    sha.update("a",1);sha.update("bc",2);
    if(sha.hexDigest()!="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")return 2;
    books::FontPackSha256 longSha;
    const std::string block(1000,'a');
    for(int i=0;i<1000;++i)longSha.update(block.data(),block.size());
    if(longSha.hexDigest()!="cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0")return 3;
    const std::string url="https://github.com/lampsonlnguyen/q2-books-fonts/releases/download/fonts-v1.0.0/serif.zip";
    if(books::githubReleaseAssetRedirect(url,"https://release-assets.githubusercontent.com/asset?sig=abc").empty() ||
       !books::githubReleaseAssetRedirect(url,"https://example.org/asset").empty() ||
       !books::githubReleaseAssetRedirect(url,"http://release-assets.githubusercontent.com/asset").empty() ||
       !books::githubReleaseAssetRedirect("https://github.com/other/repo", "https://release-assets.githubusercontent.com/asset").empty())
      return 4;
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-font-pack-remove")==0 && stateOverride && *stateOverride) {
    for(const auto& pack:books::fontPacks)
      if(std::strcmp(pack.slug,argv[2])==0)return books::removeFontPack(pack)?0:1;
    return 2;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-font-pack-install")==0 && stateOverride && *stateOverride) {
    const auto root=books::fontPackRoot();
    if(!books::fontPackDirectory(root)||!books::fontPackDirectory(root+"/ttf")||
       !books::fontPackDirectory(root+"/licenses"))return 1;
    std::string temp=root+"/.font-pack-XXXXXX";
    if(!::mkdtemp(temp.data()))return 2;
    books::FontPackStage stage{temp,{}};
    if(!books::fontPackDirectory(temp+"/ttf")||!books::fontPackDirectory(temp+"/licenses"))return 2;
    std::string error;
    if(!books::installVerifiedFontArchive(books::fontPacks[0],stage,argv[2],error)) {
      std::fprintf(stderr,"%s\n",error.c_str());return 3;
    }
    return 0;
  }
#endif
  if(argc==3 && std::strcmp(argv[1],"--opds-probe")==0) {
    // The credentials of the saved server on the same origin, if any.
    books::OpdsServer server;
    for(const auto& saved:books::loadConnectedConfig().servers)
      if(books::sameHttpOrigin(saved.url,argv[2])){server=saved;break;}
    std::string address=argv[2];
    const auto catalog=books::findOpdsFeed(address,server);
    if(catalog.error.empty() && address!=argv[2])std::printf("Books OPDS found: %s\n",address.c_str());
    if(!catalog.error.empty()) {
      std::fprintf(stderr,"Books OPDS request: %s\n",catalog.error.c_str());
      return 8;
    }
    std::printf("Books OPDS: %s, entries=%zu%s\n",
                catalog.title.c_str(),catalog.entries.size(),
                catalog.offline?" (offline copy)":"");
    for(const auto& entry:catalog.entries)
      std::printf("%s: %s\n",
        entry.kind==books::OpdsEntry::Kind::Epub?"EPUB":"CATALOG",
        entry.title.c_str());
    return 0;
  }
  if((argc==3 && std::strcmp(argv[1],"--opds-pages")==0) ||
     (argc==4 && std::strcmp(argv[1],"--opds-search")==0)) {
    // M4: follow rel="next" (at most 50 pages, no page twice), or search.
    std::string url=argv[2];
    if(argc==4) {
      const auto root=books::fetchOpdsFeed(url);
      if(!root.error.empty())return 8;
      std::string error;
      url=books::opdsSearchUrl(root,argv[3],error);
      if(url.empty()){std::fprintf(stderr,"Books OPDS search: %s\n",error.c_str());return 11;}
      std::printf("Books OPDS search URL: %s\n",url.c_str());
    }
    std::vector<std::string> seen;
    size_t total=0;
    for(int page=0;page<50 && !url.empty();++page) {
      if(std::find(seen.begin(),seen.end(),url)!=seen.end()) {
        std::puts("Books OPDS: next link loops; stopped");break;
      }
      seen.push_back(url);
      const auto feed=books::fetchOpdsFeed(url);
      if(!feed.error.empty())return 8;
      total+=feed.entries.size();
      std::printf("Books OPDS page %d: %zu entries%s\n",page+1,feed.entries.size(),
                  feed.nextHref.empty()?"":" (next)");
      for(const auto& e:feed.entries)std::printf("  %s\n",e.title.c_str());
      url=feed.nextHref;
    }
    std::printf("Books OPDS total: %zu entries in %zu pages\n",total,seen.size());
    return 0;
  }
  // M4: the first EPUB entry of a feed: its description and its cover
  // (fetched or cached), written as PPM color or a grayscale PGM.
  if(argc==4 && std::strcmp(argv[1],"--opds-cover")==0) {
    books::OpdsServer server;
    for(const auto& saved:books::loadConnectedConfig().servers)
      if(books::sameHttpOrigin(saved.url,argv[2])){server=saved;break;}
    const auto feed=books::fetchOpdsFeed(argv[2],server);
    for(const auto& entry:feed.entries) {
      if(entry.kind!=books::OpdsEntry::Kind::Epub)continue;
      std::printf("title: %s\nsummary: %s\nthumbnail: %s\n",entry.title.c_str(),
                  entry.summary.c_str(),entry.thumbnail.c_str());
      books::OpdsCover cover;
      if(!books::fetchOpdsCover(entry,server,cover)){std::puts("cover: none");return 9;}
      FILE* out=std::fopen(argv[3],"wb");
      if(!out)return 9;
      constexpr int w=books::OpdsCover::width,h=books::OpdsCover::height;
      std::vector<uint32_t> frame(HalDisplay::PIXELS,0xffffffff);
      books::grid::drawThumbnail(frame.data(),cover.image,0,0,w,h);
      const std::string_view output(argv[3]);
      const bool color=output.size()>4 && output.substr(output.size()-4)==".ppm";
      std::fprintf(out,"%s\n%d %d\n255\n",color?"P6":"P5",w,h);
      for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
        const auto pixel=frame[y*books::flow::width+x];
        const unsigned r=(pixel>>16)&255,g=(pixel>>8)&255,b=pixel&255;
        if(color) {std::fputc(r,out);std::fputc(g,out);std::fputc(b,out);}
        else std::fputc((77*r+150*g+29*b+128)>>8,out);
      }
      std::fclose(out);
      std::puts("cover: ok");
      return 0;
    }
    std::fprintf(stderr,"no EPUB entry: %s\n",feed.error.c_str());
    return 8;
  }
  if(argc==4 && std::strcmp(argv[1],"--opds-download")==0) {
    // As in the app: SIGTERM stops the transfer and removes its .part.
    if(!installExitHandlers())return 5;
    books::OpdsServer server;
    for(const auto& known:books::loadConnectedConfig().servers)
      if(books::sameHttpOrigin(known.url,argv[2])){server=known;break;}
    auto catalog=books::fetchOpdsFeed(argv[2],server);
    if(!catalog.error.empty())return 8;
    for(const auto& entry:catalog.entries) {
      if(entry.kind!=books::OpdsEntry::Kind::Epub)continue;
      std::string saved,error;
      if(!books::opdsDownloadEpub(argv[3],entry,saved,error,server)) {
        std::fprintf(stderr,"Books download: %s\n",error.c_str());
        return 9;
      }
      std::printf("Books OPDS downloaded: %s\n",saved.c_str());
      return 0;
    }
    return 10;
  }
  // "Receive books" without its screen: --receive-books <Books folder> <port>
  // (0: any) [Koona's port], until SIGTERM.
  if((argc==4 || argc==5) && std::strcmp(argv[1],"--receive-books")==0) {
    if(!installExitHandlers())return 5;
    const std::string root=argv[2];
    books::BookReceiver receiver(root,[root]{return books::readingListCsv(root);},
        static_cast<uint16_t>(std::atoi(argv[3])),
        static_cast<uint16_t>(argc==5?std::atoi(argv[4]):0));
    std::string error;
    if(!receiver.start(error)) {std::fprintf(stderr,"Books receiver: %s\n",error.c_str());return 9;}
    std::printf("Books receiver: port %u\n",static_cast<unsigned>(receiver.port()));
    std::fflush(stdout);
    while(!interrupted)::usleep(50000);
    receiver.stop();
    const auto status=receiver.status();
    std::printf("Books receiver: %u saved, last=%s, problem=%s\n",status.saved,
                status.lastPath.c_str(),status.problem.c_str());
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--reading-list")==0) {
    if(!books::saveReadingList(argv[2]))return 9;
    std::fputs(books::readingListCsv(argv[2]).c_str(),stdout);
    return 0;
  }
  if(argc==2 && std::strcmp(argv[1],"--test-sync-account")==0) {
    std::string error;
    const bool ok=books::checkKoreaderAccount(books::loadConnectedConfig(),error);
    std::puts(ok?"signed in":error.c_str());
    return ok?0:7;
  }
  if(argc==3 && std::strcmp(argv[1],"--koreader-hash")==0) {
    const auto md5=books::koReaderPartialMd5(argv[2]);
    if(md5.empty())return 9;
    std::printf("Books KOReader partial MD5: %s\n",md5.c_str());
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-koreader-sync")==0) {
    Reader reader(argv[2]);
    if(!reader.open(true))return 3;
    if(reader.chapterCount()>1 && !reader.goToChapter(1))return 4;
    if(!reader.pushReadingSync())return 5;
    if(!reader.pullReadingSync())return 6;
    std::puts("Books KOReader XPath progress roundtrip: PASS");
    return 0;
  }
  // M4 sync conflicts, one step per run (positions persist in the state
  // folder): --test-sync <epub> <chapter> push|pull [force]
  // Highlight sync without its menu: --sync-highlights <book.epub> [spine:begin:end ...]
  if(argc>=3 && std::strcmp(argv[1],"--sync-highlights")==0) {
    if(!installExitHandlers())return 5;
    for(int i=3;i<argc;++i) {
      unsigned spine=0,begin=0,end=0;
      if(std::sscanf(argv[i],"%u:%u:%u",&spine,&begin,&end)!=3 || !books::addHighlight(argv[2],{spine,begin,end}))return 2;
    }
    Reader reader(argv[2]);
    if(!reader.open(false))return 3;
    const bool ok=reader.syncHighlights();
    std::printf("%s: %s\n",ok?"ok":"failed",reader.notice().c_str());
    for(const auto& h:books::loadHighlights(argv[2]))std::printf("%u:%u:%u\n",h.spine,h.begin,h.end);
    return ok?0:1;
  }
  // A page with its footer, or the settings at a row, with the statistics in the
  // state folder: --reader-preview <book> <out.pgm> <page> [row]
  if((argc==5 || argc==6) && std::strcmp(argv[1],"--reader-preview")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    reader.startReadingStatistics();
    for(int turns=std::atoi(argv[4]);turns>0;) {
      if(reader.move(1))--turns;
      else if(!reader.isBuilding() || !reader.buildNextPages(4))break;
    }
    if(argc==6)reader.showTypographyMenu(std::atoi(argv[5]));
    std::printf("minutes left: %d\n",reader.chapterMinutesLeft());
    return reader.saveShown(argv[3],argc==5)?0:1;
  }
  // Options -> Cover Flow settings: --flow-settings-preview <Books folder> <out.ppm> [n/c/b ...]
  if(argc>=4 && std::strcmp(argv[1],"--flow-settings-preview")==0) {
    const auto shelfBooks=scanCardBooks(argv[2]);
    CardShelf shelf(shelfBooks);
    if(!shelf.open())return 4;
    shelf.enterOptions();
    shelf.enterFlowSettings();
    for(int i=4;i<argc;++i) {
      const char c=argv[i][0];
      shelf.flowSettingsInput(c=='n'?books::LogicalAction::Next:c=='c'?books::LogicalAction::Confirm:
                              c=='p'?books::LogicalAction::Previous:books::LogicalAction::Back,{});
    }
    while(shelf.animating()) {::usleep(17000);shelf.animationTick();}
    return shelf.savePgm(argv[3])?0:1;
  }
  if((argc==5 || argc==6) && std::strcmp(argv[1],"--test-sync")==0) {
    Reader reader(argv[2]);
    if(!reader.open(true))return 3;
    const int chapter=std::atoi(argv[3]);
    if(chapter>=0 && !reader.goToChapter(chapter))return 4;
    const bool force=argc==6 && std::strcmp(argv[5],"force")==0;
    const bool push=std::strcmp(argv[4],"push")==0;
    const bool ok=push?reader.pushReadingSync(force):reader.pullReadingSync(force);
    const auto& c=reader.syncConflict();
    if(c.kind!=books::SyncConflict::None) {
      std::printf("conflict %s server=%.3f local=%.3f device=%s\n",
                  c.kind==books::SyncConflict::ServerAhead?"ahead":"behind",
                  static_cast<double>(c.remote.percentage),static_cast<double>(c.local),c.remote.device.c_str());
      return 0;
    }
    std::printf("%s %s percent=%d\n",ok?"ok":"failed",reader.notice().c_str(),reader.bookPercent());
    return ok?0:7;
  }
  if(argc==3 && std::strcmp(argv[1],"--index-book")==0) {
    // Host/QEMU regression: metadata and an EPUB3 cover-image must become
    // readable cached shelf files WITHOUT constructing a Reader or Section.
    const auto result=books::indexShelfBook(argv[2]);
    books::ShelfDetails details;
    books::ShelfCover cover;
    const bool haveMetadata=books::loadShelfDetails(argv[2],details);
    const bool haveCover=books::loadShelfCover(argv[2],cover);
    std::printf("Books shelf index: metadata=%d cover=%d updated=%d title=%s author=%s\n",
       haveMetadata,haveCover,result.updated,
       haveMetadata?details.title.c_str():"",
       haveMetadata?details.author.c_str():"");
    std::printf("Books color cover: %s\n",result.flowCover?"ready":"unavailable");
    return haveMetadata && haveCover?0:5;
  }
  if(argc==3 && std::strcmp(argv[1],"--list-books")==0) {
    const auto books=scanCardBooks(argv[2]);
    for(const auto& b:books)std::printf("%s\n",b.path.c_str());
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-footnote-popup")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    for(const auto& link:reader.pageLinks()) {
      if(!reader.isFootnoteLink(link))continue;
      const auto preview=reader.footnotePreview(link);
      if(preview.find("This footnote is a short note")==std::string::npos)
        return 8;
      reader.showFootnotePopup(link);
      std::puts("Books XHTML footnote popover: PASS");
      return 0;
    }
    std::puts("Books XHTML footnote noteref missing");
    return 7;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-clippings")==0) {
    // M3: a highlight's words and a bookmark reach Clippings/<title>.txt.
    Reader reader(argv[2]);
    if(!reader.open() || !reader.beginTextSelection())return 7;
    if(!reader.stepSelection(1,true))return 8;
    const std::string words=reader.selectedText();
    if(words.empty() || !reader.saveSelectionHighlight())return 9;
    if(!reader.rememberPage())return 10;
    if(!reader.exportNotes())return 11;
    const char* state=std::getenv("BOOKS_STATE_DIR");
    if(!state)return 12;
    std::string all;
    for(const auto& name:{std::string("/Clippings")}) {
      DIR* d=opendir((std::string(state)+name).c_str());
      if(!d)return 13;
      for(dirent* e;(e=readdir(d))!=nullptr;) {
        if(e->d_name[0]=='.')continue;
        FILE* f=std::fopen((std::string(state)+name+"/"+e->d_name).c_str(),"rb");
        if(!f)continue;
        char buf[4096];size_t n;
        while((n=std::fread(buf,1,sizeof buf,f))>0)all.append(buf,n);
        std::fclose(f);
      }
      closedir(d);
    }
    std::printf("%s",all.c_str());
    if(all.find("\""+words+"\"")==std::string::npos || all.find("Bookmark")==std::string::npos)return 14;
    std::puts("Books clippings export: PASS");
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-selection-geometry")==0) {
    // A one-word page: the word's touch box must hold the glyphs' ink and a
    // press on the ink must pick that word (it picked the line below).
    Reader reader(argv[2]);
    if(!reader.open() || !reader.beginTextSelection())return 7;
    int x0=0,y0=0,x1=0,y1=0;
    if(!reader.inkBounds(x0,y0,x1,y1))return 8;
    const auto& words=reader.selectableWordsForTest();
    if(words.size()!=1)return 9;
    const auto& w=words[0];
    std::printf("ink %d,%d-%d,%d  box %d,%d %dx%d\n",x0,y0,x1,y1,w.x,w.y,w.width,w.height);
    if(y0<w.y || y1>w.y+w.height || x0<w.x-2 || x1>w.x+w.width+2)return 10;
    if(books::hitSelectableWord(words,(x0+x1)/2,(y0+y1)/2)!=0)return 11;
    std::puts("Books selection touch boxes on glyphs: PASS");
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-selection")==0) {
    Reader reader(argv[2]);
    if(!reader.open() || !reader.beginTextSelection())return 7;
    const auto selected=reader.selectedText();
    if(selected.empty())return 8;
    if(!reader.stepSelection(1))return 9;
    if(!reader.saveSelectionHighlight())return 10;
    const auto recorded=books::loadHighlights(argv[2]);
    if(recorded.empty() || recorded.front().begin>=recorded.front().end)
      return 11;
    reader.present(); // highlights must draw over actual Section page pixels
    if(!reader.eraseSelectionHighlight())return 12;
    if(!books::loadHighlights(argv[2]).empty())return 13;
    std::printf("Books unicode selection and persistent highlight: PASS (%s)\n",
                selected.c_str());
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--define")==0) {
    // DI-01: check installed dictionaries from a shell (no framebuffer).
    for(const auto& folder:books::stardictFolders())
      for(const auto& ifo:books::stardict::findDictionaries(folder))
        std::printf("dictionary: %s\n",ifo.c_str());
    const auto matches=books::lookupDefinitions(argv[2]);
    for(const auto& m:matches)
      std::printf("[%s] %s: %s\n",m.source.c_str(),m.headword.c_str(),m.text.c_str());
    return matches.empty()?1:0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-progress")==0) {
    // RD-01/02/03/06 regression: go-to-percent lands near the target and the
    // book percentage only grows; focus reading and auto turn are settings.
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    int last=-1;
    for(int target:{0,10,25,50,75,90,100}) {
      if(!reader.goToBookPercent(target))return 4;
      const int got=reader.bookPercent();
      std::printf("Books go to %d%%: chapter %d page %zu -> %d%%\n",
                  target,reader.currentChapter(),reader.currentPageIndex()+1,got);
      if(got<last)return 5;
      if(target<100 && std::abs(got-target)>6)return 6;
      if(target==100 && (!reader.atBookEnd() || got!=100))return 7;
      last=got;
    }
    if(!reader.goToBookPercent(50))return 4;
    const int before=reader.bookPercent();
    const bool focusWas=reader.preferences().focusReading;
    if(!reader.adjustPreference(16) || reader.preferences().focusReading==focusWas)return 8;
    if(std::abs(reader.bookPercent()-before)>3)return 9;  // re-layout keeps the place
    if(!reader.adjustPreference(16) || reader.preferences().focusReading!=focusWas)return 8;
    const int turnWas=reader.preferences().autoTurnSeconds;
    for(size_t i=0;i<std::size(books::autoTurnChoices);++i)
      if(!reader.adjustPreference(17))return 10;
    if(reader.preferences().autoTurnSeconds!=turnWas)return 10;  // cycles back
    std::puts("Books go-to-percent, progress, focus and auto turn: PASS");
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--test-page-links")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    const auto links=reader.pageLinks();
    std::printf("Books Page links: %zu\n",links.size());
    if(links.size()<2)return 7;
    bool followed=false;
    for(const auto& href:links) {
      if(href.find("second.xhtml")!=std::string::npos) {
        if(!reader.followLink(href))return 8;
        followed=true;break;
      }
    }
    if(!followed || !reader.hasLinkHistory())return 9;
    if(!reader.goBackFromLink() || reader.hasLinkHistory())return 10;
    std::puts("Books page link jump and return: PASS");
    return 0;
  }
  if(argc==3 && std::strcmp(argv[1],"--inspect-toc")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    reader.dumpToc();
    return 0;
  }
  if(argc==4 && std::strcmp(argv[1],"--render-images")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    if(reader.imageCount()==0)return 4;
    std::printf("Books rendered images: %zu\n",reader.imageCount());
    return reader.savePgm(argv[3])?0:5;
  }
  if(argc==4 && std::strcmp(argv[1],"--inspect-styles")==0) {
    // ZipFile retains a const std::string&: the path must outlive the archive.
    const std::string epubPath(argv[2]);
    ZipFile zip(epubPath);
    if(!zip.loadAllFileStatSlims())return 3;
    std::vector<Paragraph> paragraphs;
    if(!parseChapter(zip,epubPath,argv[3],paragraphs))return 4;
    for(size_t i=0;i<paragraphs.size();++i) {
      const auto& p=paragraphs[i];
      bool bold=false,italic=false;
      std::string content;
      for(const auto& run:p.runs) {
        bold=bold||((run.style&EpdFontFamily::BOLD)!=0);
        italic=italic||((run.style&EpdFontFamily::ITALIC)!=0);
        content+=run.text;
      }
      std::printf("paragraph=%zu align=%d rtl=%d bold=%d italic=%d mt=%d mb=%d ml=%d mr=%d indent=%d break_before=%d break_after=%d text=%s\n",
        i,static_cast<int>(p.align),p.rtl,bold,italic,
        p.block.marginTop,p.block.marginBottom,p.block.marginLeft,
        p.block.marginRight,p.block.textIndent,
        p.block.pageBreakBefore,p.block.pageBreakAfter,content.c_str());
    }
    return 0;
  }
  if((argc==3 || argc==4) && std::strcmp(argv[1],"--page-hash")==0) {
    // Fingerprint every page as shown (1-bit canvas and smooth coverage), for
    // comparing two builds pixel for pixel. An optional page limit follows.
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    const size_t limit=argc==4?static_cast<size_t>(std::strtoul(argv[3],nullptr,10)):65536;
    size_t pages=0;
    uint64_t all=14695981039346656037ull;
    size_t differing=0;
    const char* compare=std::getenv("BOOKS_HASH_COMPARE");  // each page the long way too
    for(;;) {
      const uint64_t hash=reader.shownPageHash();
      if(compare) {
        reader.setReferenceDraw(true);
        if(reader.shownPageHash()!=hash) {
          ++differing;
          std::printf("page %zu differs from its reference\n",pages);
          if(differing==1 && std::strchr(compare,'/')) {
            (void)reader.savePgm(std::string(compare)+"/reference.pgm",true);
            reader.setReferenceDraw(false);
            (void)reader.savePgm(std::string(compare)+"/shown.pgm",true);
          }
        }
        reader.setReferenceDraw(false);
      }
      std::printf("page %zu %016llx\n",pages,static_cast<unsigned long long>(hash));
      all=(all^hash)*1099511628211ull;
      if(++pages>=limit)break;
      bool moved=reader.move(1);
      while(!moved && reader.isBuilding()) {(void)reader.buildNextPages(4);moved=reader.move(1);}
      if(!moved)break;
    }
    std::printf("Books page hash: %zu pages %016llx\n",pages,static_cast<unsigned long long>(all));
    return differing?1:0;
  }
  // The cost of drawing pages, for the host, QEMU and the Q2 itself (over adb):
  // smooth text, the same the long way, and plain. --bench-draw BOOK [PAGES]
  if((argc==3 || argc==4) && std::strcmp(argv[1],"--bench-draw")==0) {
    Reader reader(argv[2]);
    if(!reader.open())return 3;
    const size_t limit=std::clamp<size_t>(argc==4?std::strtoul(argv[3],nullptr,10):40,1,2000);
    const bool smooth=reader.preferences().smoothText;
    std::array<std::vector<long long>,4> times;
    for(size_t page=0;page<limit;++page) {
      (void)reader.timeRender(true);  // its glyphs off the card first
      times[0].push_back(reader.timeRender(true));
      times[3].push_back(reader.timeRender(false));
      reader.setReferenceDraw(true);
      times[1].push_back(reader.timeRender(true));
      reader.setReferenceDraw(false);
      reader.useSmoothText(!smooth);
      times[2].push_back(reader.timeRender(true));
      reader.useSmoothText(smooth);
      bool moved=reader.move(1);
      while(!moved && reader.isBuilding()) {(void)reader.buildNextPages(4);moved=reader.move(1);}
      if(!moved)break;
    }
    const char* names[]={smooth?"smooth":"plain","reference",smooth?"plain":"smooth","cached"};
    for(size_t i=0;i<times.size();++i) {
      std::sort(times[i].begin(),times[i].end());
      const auto n=times[i].size();
      std::printf("Books draw %s: pages=%zu p50_us=%lld p95_us=%lld max_us=%lld\n",names[i],n,
                  times[i][(n-1)/2],times[i][(n-1)*95/100],times[i].back());
    }
    return 0;
  }
  if(argc==4 && std::strcmp(argv[1],"--card-info-preview")==0) {
    const auto books=scanCardBooks(argv[2]);
    if(books.empty())return 4;
    CardShelf shelf(books);
    if(!shelf.open())return 4;
    shelf.enterBrowser();
    shelf.showLocalInfo();
    return shelf.localInfoOpen() && shelf.savePgm(argv[3])?0:5;
  }
  if(argc==4 && std::strcmp(argv[1],"--card-preview")==0) {
    const auto books=scanCardBooks(argv[2]);
    CardShelf shelf(books);
    return shelf.open() && shelf.savePgm(argv[3])?0:4;
  }
  if(argc==4 && std::strcmp(argv[1],"--card-search-preview")==0) {
    const auto books=scanCardBooks(argv[2]);
    CardShelf shelf(books);
    if(!shelf.open())return 4;
    shelf.enterBrowser();
    shelf.enterSearch();
    return shelf.savePgm(argv[3])?0:4;
  }
  bool dry=false,render=false,walk=false,renderWalk=false,benchmark=false,smooth=false,smoothCheck=false;
  std::string path,output;
  if(argc==3 && std::strcmp(argv[1],"--validate")==0) {
    dry=true;path=argv[2];
  } else if(argc==3 && std::strcmp(argv[1],"--walk")==0) {
    dry=true;walk=true;path=argv[2];
  }
  else if(argc==3 && std::strcmp(argv[1],"--render-walk")==0) {
    dry=true;renderWalk=true;path=argv[2];
  } else if(argc==3 && std::strcmp(argv[1],"--bench")==0) {
    dry=true;benchmark=true;path=argv[2];
  } else if(argc==4 && std::strcmp(argv[1],"--render")==0) {
    dry=true;render=true;path=argv[2];output=argv[3];
  } else if(argc==3 && std::strcmp(argv[1],"--smooth-check")==0) {
    dry=true;smoothCheck=true;path=argv[2];
  } else if(argc==4 && std::strcmp(argv[1],"--render-smooth")==0) {
    dry=true;render=true;smooth=true;path=argv[2];output=argv[3];
  } else if (argc==2 && argv[1][0] != '-') {
    path=argv[1];
  } else { usage();return 2; }
  if (!books::isBookFilename(path)) {
    std::fputs("Books: open an .epub, .txt, .md, .html, .htm, .mobi or .prc book\n",stderr);
    return 2;
  }
  if(!dry && onCard)(void)books::migrateLegacyState(books::kLegacyStateDir,stateDir);
  if(!dry && !installExitHandlers())return 5;
  // Destroy the reader and flush progress before releasing the input socket.
  books::Q2SocketInput input;
  const auto openStart=std::chrono::steady_clock::now();
  Reader reader(std::move(path));
  const bool opened=reader.open(!dry);
  if(interrupted)return 0;
  if(!opened) {
    std::fputs("Books: EPUB not supported by current reader slice\n",stderr);
    return 3;
  }
  if(dry) {
    if(benchmark) {
      const auto openEnd=std::chrono::steady_clock::now();
      reader.render(); // includes the first page's SD read and glyph paint
      const auto firstRenderEnd=std::chrono::steady_clock::now();
      // Reuse the identical raster; never repeatedly inflate EPUB pages.
      constexpr int REPEAT_FRAMES=32;
      for(int i=0;i<REPEAT_FRAMES;++i)reader.render();
      const auto repeatedEnd=std::chrono::steady_clock::now();
      size_t advanced=0;
      constexpr size_t SAMPLE_PAGES=64;
      while(advanced<SAMPLE_PAGES) {
        if(reader.move(1)) {++advanced;continue;}
        if(!reader.isBuilding())break;
        (void)reader.buildNextPages(4);
      }
      const auto elapsed=std::chrono::steady_clock::now();
      struct rusage usage{};
      (void)getrusage(RUSAGE_SELF,&usage);
      const auto openMs=std::chrono::duration_cast<std::chrono::milliseconds>(
        openEnd-openStart).count();
      const auto firstRenderUs=std::chrono::duration_cast<std::chrono::microseconds>(
        firstRenderEnd-openEnd).count();
      const auto cachedRenderUs=std::chrono::duration_cast<std::chrono::microseconds>(
        repeatedEnd-firstRenderEnd).count()/REPEAT_FRAMES;
      const auto turnMs=std::chrono::duration_cast<std::chrono::milliseconds>(
        elapsed-repeatedEnd).count();
      std::printf(
        "Books benchmark: open_ms=%lld first_render_us=%lld "
        "cached_render_us=%lld sample_pages=%zu walk_ms=%lld "
        "maxrss_kb=%ld read_blocks=%ld written_blocks=%ld\n",
        static_cast<long long>(openMs),
        static_cast<long long>(firstRenderUs),
        static_cast<long long>(cachedRenderUs),
        advanced,static_cast<long long>(turnMs),
        usage.ru_maxrss,usage.ru_inblock,usage.ru_oublock);
      return 0;
    }
    if(renderWalk) {
      // Exercise the actual font/glyph/page rasterizer, not just page indexes.
      // This catches the blank-reader regression after prolonged wheel turns.
      size_t forward=0,backward=0;
      reader.render();
      if(!reader.lastRenderSucceeded() || !reader.pageHasVisibleInk())return 9;
      while(forward<2048) {
        if(reader.move(1)) {
          reader.render();
          if(!reader.lastRenderSucceeded() || !reader.pageHasVisibleInk()) {
            std::fprintf(stderr,"Books: blank rendered page after %zu forward turns\n",
                         forward+1);
            return 9;
          }
          ++forward;
          continue;
        }
        if(reader.isBuilding()) {
          (void)reader.buildNextPages(4);
          continue;
        }
        break;
      }
      if(forward>=2048)return 7;
      while(backward<2048 && reader.move(-1)) {
        reader.render();
        if(!reader.pageHasVisibleInk())return 9;
        ++backward;
      }
      if(backward!=forward)return 8;
      std::printf("Books rendered %zu pages forward and %zu backward without blank text\n",
                  forward,backward);
      return forward>=10?0:8;
    }
    if(walk) {
      // Exercise real page/spine transitions and the backward boundary.
      // Limit iterations defensively for corrupt EPUBs.
      size_t forward=0,backward=0;
      while(forward<65536) {
        if(reader.move(1)) {++forward;continue;}
        // A page may not have been produced by the latest incremental
        // parse chunk; don't mistake its temporary watermark for EOF.
        if(reader.isBuilding()) {
          (void)reader.buildNextPages(4);
          continue;
        }
        break;
      }
      if(forward>=65536)return 7;
      while(backward<65536 && reader.move(-1))++backward;
      if(backward>=65536||forward!=backward)return 8;
      std::printf("Books walked %zu pages forward and %zu backward\n",
          forward,backward);
    }
    reader.report();
    if (render && !reader.savePgm(output,smooth)) return 4;
    if (smoothCheck) {
      reader.setReferenceDraw(true);
      reader.render();
      size_t pixels=0;double dx=0,dy=0;
      const double iou=reader.smoothGlyphAgreement(&pixels,&dx,&dy);
      if(iou<0){std::puts("Books smooth glyph agreement: no TrueType glyphs on the page");return 6;}
      std::printf("Books smooth glyph agreement: IoU %.3f over %zu ink pixels, centre shift %+.2f %+.2f px\n",
                  iou,pixels,dx,dy);
    }
    return 0;
  }
  if(!input.open()) {
    std::fputs("Books: input socket unavailable, refusing interactive mode\n",stderr);
    return 5;
  }
  reader.present();
  reader.startReadingStatistics();
  bool typeMenu=false;
  int typeSelection=0;
  // The Books handoff reader has no shelf, so it offers the settings rows and
  // the reading actions that need none: not bookmarks, links, selection or sync.
  constexpr int kHandoffItems[]={0,1,2,3,4,5,6,7,kPageWarmthItem,kSmoothTextItem,kTimeLeftItem,16,17,18,21,22,23,19};
  bool aboutShown=false;
  constexpr int kHandoffCount=static_cast<int>(std::size(kHandoffItems));
  int handoffIndex=0;
  bool percentDialog=false;
  int percentValue=0;
  auto nextAutoTurn=ReaderClock::time_point::max();
  auto nextStatusCheck=ReaderClock::now();
  books::Q2Controls controls(loadWheelSensitivity());
  // A wheel datagram can carry several ticks (MappedEvent::repeat): play each as
  // its own step, before reading the next datagram.
  books::LogicalAction pendingAction=books::LogicalAction::None;
  int pendingRepeat=0;
  const auto pageShowing=[&] {
    return !reader.searchOpen() && !reader.searchPreview() && !typeMenu &&
        !percentDialog && !aboutShown;
  };
  while(!interrupted) {
    reader.sampleReadingStatistics(pageShowing());
    reader.flushPosition(false);
    books::PhysicalEvent event{};
    if (pendingRepeat==0 && !input.receive(event)) {
      if(reader.searchOpen() && reader.searchRunning()) {reader.searchTick(&input);continue;}
      if(!reader.searchOpen() && !reader.searchPreview() && !typeMenu && !percentDialog && !aboutShown && ReaderClock::now()>=nextStatusCheck) {
        nextStatusCheck=ReaderClock::now()+std::chrono::seconds(1);
        if(reader.statusChanged())reader.present();
      }
      const auto beforeTurn=nextAutoTurn;
      const auto turnDue=autoTurnTick(reader,pageShowing(),nextAutoTurn);
      if(beforeTurn!=ReaderClock::time_point::max() && nextAutoTurn!=beforeTurn &&
         beforeTurn<=ReaderClock::now())continue;
      if(waitForReaderInput(input,std::min(reader.nextPositionFlush(),turnDue))<0) {
        std::fputs("Books: input socket poll failed\n",stderr);
        return 5;
      }
      continue;
    }
    if(interrupted)break;
    books::LogicalAction action;
    if(pendingRepeat>0) {
      --pendingRepeat;
      event=books::PhysicalEvent{};
      event.kind=books::PhysicalKind::WheelStep;
      action=pendingAction;
    } else {
      const auto mapped=controls.translate(event);
      action=mapped.action;
      if(mapped.repeat>1){pendingAction=mapped.action;pendingRepeat=mapped.repeat-1;}
    }
    bool changed=false;
    nextAutoTurn=ReaderClock::time_point::max();  // any input restarts the interval
    if(pageShowing() && (action!=books::LogicalAction::None ||
        event.kind==books::PhysicalKind::TouchDown))reader.readingInteraction();
    if(reader.searchOpen()) {
      const auto result=reader.bookSearchInput(action,event);
      if(result==Reader::SearchInput::Book) {typeMenu=false;reader.present();}
      if(result==Reader::SearchInput::Close) {
        if(reader.searchPreview()) {(void)reader.restoreSearchOrigin();typeMenu=false;}
        if(typeMenu)reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
        else reader.present();
      }
      continue;
    }
    if(reader.handleSearchPreview(action,event))continue;
    if(percentDialog) {
      const auto result=handlePercentInput(reader,action,event,percentValue);
      if(result==PercentResult::Open)continue;
      percentDialog=false;
      if(result==PercentResult::Moved){typeMenu=false;reader.present();}
      else reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
      continue;
    }
    if(typeMenu && aboutShown) {
      if(action==books::LogicalAction::Back || action==books::LogicalAction::Confirm ||
         action==books::LogicalAction::Next || action==books::LogicalAction::Previous ||
         event.kind==books::PhysicalKind::TouchUp) {
        aboutShown=false;reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
      }
      continue;
    }
    if(typeMenu) {
      if(action==books::LogicalAction::Back) {
        typeMenu=false;
        reader.present();
      } else if(action==books::LogicalAction::Previous ||
                action==books::LogicalAction::Next) {
        handoffIndex=(handoffIndex+
            (action==books::LogicalAction::Next?1:kHandoffCount-1))%kHandoffCount;
        typeSelection=kHandoffItems[handoffIndex];
        reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
      } else if(action==books::LogicalAction::Confirm ||
                event.kind==books::PhysicalKind::TouchUp) {
        if(event.kind==books::PhysicalKind::TouchUp) {
          // Map the touched row back to a menu item; rows this reader does
          // not offer are ignored.
          const int tapped=books::MenuLayout::itemAt(
              Reader::menuFirstRow(handoffIndex,kHandoffCount),kHandoffCount,event.y);
          if(tapped<0)continue;
          handoffIndex=tapped;
          typeSelection=kHandoffItems[handoffIndex];
        }
        if(typeSelection==19) {
          aboutShown=true;
          reader.showAbout();
          continue;
        }
        if(typeSelection==22) {reader.enterBookSearch();continue;}
        if(typeSelection==21) {
          (void)reader.exportNotes();
          reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
          continue;
        }
        if(typeSelection==18) {
          percentDialog=true;
          percentValue=reader.bookPercent();
          reader.showPercentDialog(percentValue);
          continue;
        }
        if(typeSelection>=2)(void)reader.adjustPreference(typeSelection);
        else {
          auto next=reader.typography();
          if(typeSelection==0) {
            next.family=books::nextInstalledTypographyFamily(next);
            next.size=books::nearestTypographySize(next);
          } else next.size=books::nextInstalledTypographySize(next);
          (void)reader.configureTypography(next);
        }
        reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
      }
      continue;
    }
    if(action==books::LogicalAction::Confirm ||
       (event.kind==books::PhysicalKind::TouchUp && event.y<45)) {
      typeMenu=true;
      reader.showTypographyMenu(typeSelection,kHandoffItems,kHandoffCount);
      continue;
    }
    if(action==books::LogicalAction::Back) {
      break;
    }
    if(action==books::LogicalAction::Next)changed=reader.move(1,true);
    if(action==books::LogicalAction::Previous)changed=reader.move(-1);
    if(event.kind==books::PhysicalKind::TouchUp) {
      changed=reader.move(event.x>=187?1:-1,true);
    }
    if(changed)reader.present();
  }
  return 0;
}
