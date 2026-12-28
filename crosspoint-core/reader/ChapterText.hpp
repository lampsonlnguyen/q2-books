// SPDX-License-Identifier: MIT
#pragma once
// One chapter's text with, for each character, its CrossPoint visible-text
// offset (as Highlights.hpp stores) and the element it is in, as an XPath.
// It lets a highlight be named the way Kavita does: the XPath of its first
// and last block, and the exact words between.
#include "BookSearch.hpp"
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <expat.h>

namespace books {
class ChapterText {
 public:
  struct Range {uint32_t begin=0,end=0;bool valid() const {return begin<end;}};
  struct Passage {std::string text,startPath,endPath;size_t utf16=0;};
 private:
  static constexpr size_t maxCharacters=2u*1024*1024,maxPaths=200000;
  struct Char {uint32_t cp,offset;};
  struct Block {uint32_t first;std::string path;};
  struct Level {std::string path;std::vector<std::pair<std::string,int>> children;bool isInline=false;};
  std::vector<Char> chars_;
  std::vector<Block> blocks_;                        // by first character
  std::unordered_map<std::string,uint32_t> starts_;  // element path or id("…") -> first character
  std::vector<Level> levels_;
  uint32_t offset_=0;
  size_t depth_=0,body_=0,skip_=0,rp_=0;
  bool overflow_=false;

  static std::string lower(std::string_view s) {
    std::string out(s);
    for(char& c:out)if(c>='A' && c<='Z')c=static_cast<char>(c+32);
    return out;
  }
  // The elements Kavita looks past for a highlight's block (AnnotationHelper.InlineTags).
  static bool inlineTag(std::string_view tag) {
    for(const auto* name:{"em","strong","i","b","span","a","cite","sup","sub","small","mark","code","kbd","samp","var",
                          "q","abbr","dfn","u","s","del","ins","strike","font","big","tt","nobr","ruby","rt","rp","bdi",
                          "bdo","time","label"})
      if(tag==name)return true;
    return false;
  }
  const std::string& blockPath() const {
    size_t i=levels_.size()-1;
    while(i>0 && levels_[i].isInline)--i;
    return levels_[i].path;
  }
  void remember(std::string key) {
    if(starts_.size()<maxPaths)starts_.emplace(std::move(key),static_cast<uint32_t>(chars_.size()));
  }
  static void XMLCALL start(void* user,const XML_Char* name,const XML_Char** atts) {
    auto& self=*static_cast<ChapterText*>(user);
    ++self.depth_;
    const std::string tag=lower(name);
    if(!self.body_) {
      if(tag!="body")return;
      self.body_=self.depth_;
      self.levels_.push_back({"//body",{},false});
    } else {
      auto& siblings=self.levels_.back().children;
      auto it=std::find_if(siblings.begin(),siblings.end(),[&](const auto& c){return c.first==tag;});
      if(it==siblings.end())it=siblings.insert(it,{tag,0});
      const std::string path=self.levels_.back().path+"/"+tag+"["+std::to_string(++it->second)+"]";
      self.levels_.push_back({path,{},inlineTag(tag)});
      self.remember(path);
    }
    for(size_t i=0;atts[i];i+=2)
      if(std::string_view(atts[i])=="id")self.remember("id(\""+std::string(atts[i+1])+"\")");
    if(tag=="rp" && !self.rp_)self.rp_=self.depth_;
    else if(!self.skip_ && VisibleTextUtils::isNonVisibleElement(tag))self.skip_=self.depth_;
  }
  static void XMLCALL end(void* user,const XML_Char*) {
    auto& self=*static_cast<ChapterText*>(user);
    if(self.skip_==self.depth_)self.skip_=0;
    if(self.rp_==self.depth_)self.rp_=0;
    if(self.body_ && !self.levels_.empty())self.levels_.pop_back();
    if(self.body_==self.depth_)self.body_=0;
    --self.depth_;
  }
  static void XMLCALL data(void* user,const XML_Char* bytes,int size) {
    auto& self=*static_cast<ChapterText*>(user);
    if(!self.body_ || self.skip_ || self.levels_.empty())return;
    const auto* ptr=reinterpret_cast<const unsigned char*>(bytes);
    const auto* stop=ptr+size;
    if(const auto& path=self.blockPath();self.blocks_.empty() || self.blocks_.back().path!=path)
      self.blocks_.push_back({static_cast<uint32_t>(self.chars_.size()),path});
    while(ptr<stop) {
      const uint32_t cp=utf8NextCodepoint(&ptr);
      if(self.chars_.size()>=maxCharacters){self.overflow_=true;return;}
      // Ruby parentheses are text to Kavita, but have no offset of their own.
      self.chars_.push_back({cp,self.offset_});
      if(!self.rp_)++self.offset_;
    }
  }
  static bool blank(uint32_t cp) {return bookSearchSpace(cp) || cp==0x85;}
  size_t blockOf(size_t index) const {
    const auto it=std::upper_bound(blocks_.begin(),blocks_.end(),index,
        [](size_t i,const Block& b){return i<b.first;});
    return static_cast<size_t>(it-blocks_.begin())-1;
  }
  size_t blockEnd(size_t block) const {return block+1<blocks_.size()?blocks_[block+1].first:chars_.size();}

 public:
  void attach(XML_Parser parser) {
    XML_SetUserData(parser,this);
    XML_SetElementHandler(parser,start,end);
    XML_SetCharacterDataHandler(parser,data);
  }
  bool usable() const {return !overflow_ && !chars_.empty();}

  // The words from one visible offset to another, white space collapsed.
  bool passage(Range range,Passage& out) const {
    out={};
    if(!usable() || !range.valid())return false;
    const auto from=[&](uint32_t offset) {
      return static_cast<size_t>(std::lower_bound(chars_.begin(),chars_.end(),offset,
          [](const Char& c,uint32_t o){return c.offset<o;})-chars_.begin());
    };
    size_t first=from(range.begin),last=from(range.end);
    while(first<last && blank(chars_[first].cp))++first;
    while(last>first && blank(chars_[last-1].cp))--last;
    if(first>=last || last-first>20000)return false;
    size_t block=blockOf(first);
    out.startPath=blocks_[block].path;
    bool gap=false;
    for(size_t i=first;i<last;++i) {
      if(i>=blockEnd(block)){++block;gap=true;}
      if(blank(chars_[i].cp)){gap=true;continue;}
      if(gap && !out.text.empty()){out.text+=' ';++out.utf16;}
      gap=false;
      utf8case::put(out.text,chars_[i].cp);
      out.utf16+=chars_[i].cp>0xffff?2:1;
    }
    out.endPath=blocks_[blockOf(last-1)].path;
    return !out.text.empty();
  }

  // An XPath as this chapter spells it: lower case, every index written.
  static std::string canonical(std::string_view path) {
    if(path.starts_with("id("))return std::string(path);
    std::string s=lower(path);
    if(s.starts_with("/body"))s.insert(0,1,'/');
    std::string out;
    size_t at=0,part=0;
    while(at<s.size()) {
      size_t next=s.find('/',at);
      if(next==std::string::npos)next=s.size();
      std::string piece=s.substr(at,next-at);
      if(!piece.empty()) {
        if(piece.starts_with("text()"))break;
        if(part++==0)out="//"+(piece.starts_with("body")?std::string("body"):piece);
        else out+="/"+piece+(piece.back()==']'?"":"[1]");
      }
      at=next+1;
    }
    return out;
  }

  // Where |text| is: from the element |path| on, else anywhere in the chapter.
  Range find(std::string_view text,std::string_view path) const {
    std::vector<uint32_t> want;
    for(const auto* p=reinterpret_cast<const unsigned char*>(text.data()),*stop=p+text.size();p<stop;) {
      const uint32_t cp=utf8NextCodepoint(&p);
      if(cp==0)break;
      if(!blank(cp))want.push_back(cp);
    }
    if(!usable() || want.empty() || want.size()>20000)return {};
    size_t from=0;
    if(const auto it=starts_.find(canonical(path));it!=starts_.end())from=it->second;
    for(;;) {
      // White space is compared by neither side: Kavita joins blocks its own way.
      for(size_t i=from;i<chars_.size();++i) {
        if(chars_[i].cp!=want[0])continue;
        size_t at=i,matched=0;
        while(at<chars_.size() && matched<want.size()) {
          if(blank(chars_[at].cp)){++at;continue;}
          if(chars_[at].cp!=want[matched])break;
          ++at;++matched;
        }
        if(matched==want.size())return {chars_[i].offset,chars_[at-1].offset+1};
      }
      if(from==0)return {};
      from=0;
    }
  }
};
} // namespace books
