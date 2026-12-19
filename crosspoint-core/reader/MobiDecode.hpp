// SPDX-License-Identifier: MIT
#pragma once
// Legacy Palm database reader. Source offsets remain intact until packaging.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace books::mobipkg {
constexpr size_t maxText=8u*1024*1024, maxRecord=128u*1024, maxRecords=16384;
constexpr size_t maxImage=4u*1024*1024;
constexpr size_t maxDictionary=4u*1024*1024, maxExpansion=1024u*1024, maxPhrases=262144;
inline unsigned byte(std::string_view s,size_t i) {return static_cast<unsigned char>(s[i]);}
inline uint16_t be16(std::string_view s,size_t i) {return (byte(s,i)<<8)|byte(s,i+1);}
inline uint32_t be32(std::string_view s,size_t i) {return (uint32_t(be16(s,i))<<16)|be16(s,i+2);}
inline bool xmlChar(unsigned c) {return c==9 || c==10 || c==13 || (c>=32 && c<=0xd7ff) || (c>=0xe000 && c<=0xfffd) || (c>=0x10000 && c<=0x10ffff);}
inline void utf8(std::string& out,unsigned c) {
  if(!xmlChar(c))c=0xfffd;
  if(c<128)out+=char(c);
  else if(c<2048){out+=char(0xc0|(c>>6));out+=char(0x80|(c&63));}
  else if(c<65536){out+=char(0xe0|(c>>12));out+=char(0x80|((c>>6)&63));out+=char(0x80|(c&63));}
  else {out+=char(0xf0|(c>>18));out+=char(0x80|((c>>12)&63));out+=char(0x80|((c>>6)&63));out+=char(0x80|(c&63));}
}
inline unsigned codepoint(std::string_view s,size_t& i,bool latin,bool& valid) {
  const unsigned c=byte(s,i++);
  if(c<128)return c;
  if(latin) {
    constexpr unsigned cp[]={0x20ac,0xfffd,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,0x2c6,0x2030,0x160,0x2039,0x152,0xfffd,0x17d,0xfffd,0xfffd,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,0x2dc,0x2122,0x161,0x203a,0x153,0xfffd,0x17e,0x178};
    return c<160?cp[c-128]:c;
  }
  const unsigned n=c>=0xc2&&c<=0xdf?1:c>=0xe0&&c<=0xef?2:c>=0xf0&&c<=0xf4?3:0;
  unsigned v=c&((1u<<(6-n))-1);
  if(!n || n>s.size()-i){valid=false;return 0xfffd;}
  for(unsigned k=0;k<n;++k){const unsigned b=byte(s,i+k);if((b&0xc0)!=0x80){valid=false;return 0xfffd;}v=(v<<6)|(b&63);}
  i+=n;
  if(v<(n==1?0x80u:n==2?0x800u:0x10000u) || v>0x10ffff || (v>=0xd800&&v<=0xdfff)){valid=false;return 0xfffd;}
  return v;
}
inline bool validUtf8(std::string_view s) {bool valid=true;for(size_t i=0;i<s.size()&&valid;)(void)codepoint(s,i,false,valid);return valid;}
inline std::string metadataText(std::string_view s,unsigned encoding,size_t limit=4096) {
  if(s.size()>limit)return {};
  std::string out;bool valid=true;
  for(size_t i=0;i<s.size();){const unsigned c=codepoint(s,i,encoding==1252,valid);utf8(out,c<32?' ':c);}
  if(!valid || out.size()>limit)return {};
  const auto first=out.find_first_not_of(' ');return first==out.npos?std::string{}:out.substr(first,out.find_last_not_of(' ')-first+1);
}
inline bool decodeRecord(std::string_view in,std::string& out) {
  constexpr size_t limit=64*1024;out.clear();
  for(size_t i=0;i<in.size();) {
    const unsigned c=byte(in,i++);
    if(c>=1&&c<=8){if(c>in.size()-i||c>limit-out.size())return false;out.append(in.substr(i,c));i+=c;}
    else if(c<128){if(out.size()==limit)return false;out+=char(c);}
    else if(c>=192){if(limit-out.size()<2)return false;out+=' ';out+=char(c^128);}
    else {if(i==in.size())return false;const unsigned pair=(c<<8)|byte(in,i++),distance=(pair>>3)&2047,count=(pair&7)+3;
      if(!distance||distance>out.size()||count>limit-out.size())return false;
      for(unsigned k=0;k<count;++k)out+=out[out.size()-distance];}
  }
  return true;
}
inline bool trimExtras(std::string_view& in,unsigned flags) {
  for(unsigned bits=flags>>1;bits;bits>>=1)if(bits&1){
    size_t n=0;bool stop=false;
    for(unsigned j=0;j<4&&j<in.size();++j){const unsigned c=byte(in,in.size()-1-j);n|=size_t(c&127)<<(7*j);if(c&128){stop=true;break;}}
    if(!stop||!n||n>in.size())return false;
    in.remove_suffix(n);
  }
  if(flags&1){if(in.empty())return false;const size_t n=(byte(in,in.size()-1)&3)+1;if(n>in.size())return false;in.remove_suffix(n);}
  return true;
}
struct CloseFile {void operator()(FILE* f) const {if(f)std::fclose(f);}};
using File=std::unique_ptr<FILE,CloseFile>;
inline File openSource(const std::string& path) {
  const int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
  FILE* f=fd<0?nullptr: ::fdopen(fd,"rb");if(fd>=0&&!f)::close(fd);return File(f);
}
inline bool readAt(FILE* f,size_t at,size_t n,std::string& out) {
  // Positioned reads: one syscall per record, without refilling a stdio buffer.
  out.resize(n);if(!f)return false;
  for(size_t done=0;done<n;){const ssize_t got=::pread(::fileno(f),out.data()+done,n-done,static_cast<off_t>(at+done));
    if(got<0&&errno==EINTR)continue;
    if(got<=0)return false;
    done+=static_cast<size_t>(got);}
  return true;
}
// HUFF/CDIC ("high compression", type 17480). The dictionary is typically well
// under 1 MB, so it stays in RAM while decoding: a phrase lookup per few output
// bytes must never become an SD read. Everything is freed with the decoder.
struct HuffDecoder {
  struct Phrase {uint32_t at;uint16_t length;bool literal;};
  std::array<uint32_t,256> lookup{};
  std::array<uint64_t,33> low{},high{};
  std::vector<Phrase> phrases;
  std::string store;size_t storeLimit=0;
  bool load(FILE* f,const std::vector<size_t>& offsets,size_t first,size_t count) {
    if(offsets.size()<2||count<2||first>=offsets.size()-1||count>offsets.size()-1-first)return false;
    std::string s;
    const auto read=[&](size_t i){const size_t n=offsets[i+1]-offsets[i];return n<=maxRecord&&readAt(f,offsets[i],n,s);};
    if(!read(first)||s.size()<24||s.compare(0,4,"HUFF")||be32(s,4)!=24)return false;
    const size_t a=be32(s,8),b=be32(s,12);
    if(a>s.size()||s.size()-a<1024||b>s.size()||s.size()-b<256)return false;
    for(size_t i=0;i<256;++i){const uint32_t v=be32(s,a+4*i);const unsigned n=v&31;if(!n||(n<=8&&!(v&128)))return false;lookup[i]=v;}
    for(unsigned n=1;n<=32;++n){low[n]=uint64_t(be32(s,b+8*(n-1)))<<(32-n);high[n]=((uint64_t(be32(s,b+8*(n-1)+4))+1)<<(32-n))-1;}
    const size_t bytes=offsets[first+count]-offsets[first+1];if(bytes>maxDictionary)return false;
    // Reserved once: views into the store stay valid while phrases are memoized.
    storeLimit=bytes+maxExpansion;store.clear();store.reserve(storeLimit);phrases.clear();
    size_t total=0;unsigned bits=0;
    for(size_t i=first+1;i<first+count;++i){
      if(!read(i)||s.size()<16||s.compare(0,4,"CDIC")||be32(s,4)!=16)return false;
      const size_t declared=be32(s,8);const unsigned width=be32(s,12);
      if(!declared||declared>maxPhrases||width>16)return false;
      if(i==first+1){total=declared;bits=width;phrases.reserve(total);}
      if(declared!=total||width!=bits||phrases.size()>=total)return false;
      const size_t n=std::min(size_t(1)<<bits,total-phrases.size()),base=store.size();
      if(n>(s.size()-16)/2)return false;
      for(size_t j=0;j<n;++j){
        const size_t p=16+be16(s,16+2*j);if(p<16+2*n||s.size()<2||p>s.size()-2)return false;
        const unsigned h=be16(s,p),length=h&32767;if(length>s.size()-p-2)return false;
        phrases.push_back({static_cast<uint32_t>(base+p+2),static_cast<uint16_t>(length),(h&32768)!=0});
      }
      store+=s;
    }
    return phrases.size()==total;
  }
  bool expand(std::string_view data,std::string& out,unsigned depth,size_t& work) {
    if(depth>32)return false;
    uint64_t window=0;unsigned have=0;
    for(size_t at=0;;){
      while(have<=56&&at<data.size()){window|=uint64_t(byte(data,at++))<<(56-have);have+=8;}
      if(!have)return true;
      if(!work)return false;
      --work;
      const uint32_t code=static_cast<uint32_t>(window>>32),entry=lookup[code>>24];unsigned n=entry&31;
      uint64_t ceiling;
      if(entry&128)ceiling=((uint64_t(entry>>8)+1)<<(32-n))-1;
      else {while(n<=32&&code<low[n])++n;if(n>32)return have<8;ceiling=high[n];}
      if(n>have)return true; // padding bits at the end of a record
      if(code>ceiling)return false;
      const uint64_t index=(ceiling-code)>>(32-n);if(index>=phrases.size())return false;
      window<<=n;have-=n;
      const Phrase phrase=phrases[index];const auto bytes=std::string_view(store).substr(phrase.at,phrase.length);
      if(phrase.literal){if(bytes.size()>64*1024-out.size())return false;out.append(bytes);continue;}
      const size_t start=out.size();if(!expand(bytes,out,depth+1,work))return false;
      // Keep the expansion, so each nested phrase is decoded once per book.
      const size_t length=out.size()-start;
      if(length<=65535&&length<=storeLimit-store.size()){phrases[index]={static_cast<uint32_t>(store.size()),static_cast<uint16_t>(length),true};store.append(out,start,length);}
    }
  }
  bool decode(std::string_view data,std::string& out){out.clear();size_t work=262144;return expand(data,out,0,work);}
};
inline int imageType(std::string_view s) {
  if(s.starts_with("\x89PNG\r\n\x1a\n"))return 1;
  if(s.starts_with("\xff\xd8\xff"))return 2;
  if(s.starts_with("GIF87a")||s.starts_with("GIF89a"))return 3;
  return 0;
}
struct Book {
  std::string text,title,author,publisher,description,isbn,asin,language,cover;
  unsigned encoding=65001;bool html=false,hasCover=false;
  size_t firstImage=0,coverIndex=0;
  std::vector<size_t> offsets;
};
inline bool imageBytes(FILE* f,const Book& b,size_t recindex,std::string& out) {
  if(!recindex||!b.firstImage||b.offsets.empty()||recindex>b.offsets.size()-1-b.firstImage)return false;
  const size_t i=b.firstImage+recindex-1,n=b.offsets[i+1]-b.offsets[i];
  return n>=8&&n<=maxImage&&readAt(f,b.offsets[i],n,out)&&imageType(out);
}
inline bool readBook(const std::string& path,Book& book,std::string& error,bool metadataOnly=false,bool artwork=true,FILE* spool=nullptr) {
  const auto fail=[&](const char* e){error=e;return false;};
  auto file=openSource(path);struct stat st{};
  if(!file||::fstat(::fileno(file.get()),&st)!=0||!S_ISREG(st.st_mode)||st.st_size<78||st.st_size>128ll*1024*1024)return fail("Invalid Palm database");
  const size_t size=static_cast<size_t>(st.st_size);std::string h,table,record;
  if(!readAt(file.get(),0,78,h))return fail("Invalid Palm header");
  const auto kind=std::string_view(h).substr(60,8);
  if((be16(h,32)&1)||(kind!="BOOKMOBI"&&kind!="TEXtREAd"))return fail("Not a supported Palm ebook");
  const size_t count=be16(h,76);
  if(count<2||count>maxRecords||78+count*8>size||!readAt(file.get(),78,count*8,table))return fail("Invalid record table");
  book={};book.offsets.reserve(count+1);
  for(size_t i=0;i<count;++i){const size_t off=be32(table,i*8);if(off<78+count*8||off>size||(!book.offsets.empty()&&off<book.offsets.back()))return fail("Invalid record offset");book.offsets.push_back(off);}
  book.offsets.push_back(size);const auto& off=book.offsets;
  if(off[1]-off[0]<16||off[1]-off[0]>maxRecord||!readAt(file.get(),off[0],off[1]-off[0],record))return fail("Invalid ebook header");
  const unsigned compression=be16(record,0),records=be16(record,8);const size_t expected=be32(record,4);
  if(be16(record,12))return fail("DRM-protected MOBI/PRC");
  if(!metadataOnly&&compression!=1&&compression!=2&&compression!=17480)return fail("Unsupported MOBI compression");
  const size_t limit=spool?32u*1024*1024:maxText;
  if(!expected||!records||records>=count||(!metadataOnly&&expected>limit))return fail("Invalid records or decoded text exceeds import limit");
  HuffDecoder huff;size_t textEnd=limit;unsigned flags=0;size_t cover=size_t(-1),thumb=size_t(-1);
  book.html=kind=="BOOKMOBI";
  if(book.html){
    if(record.size()<40||record.compare(16,4,"MOBI"))return fail("Invalid MOBI header");
    const size_t length=be32(record,20);if(length<24||length>record.size()-16)return fail("Invalid MOBI header length");
    book.encoding=be32(record,28);if(book.encoding!=1252&&book.encoding!=65001)return fail("Unsupported text encoding");
    const unsigned version=be32(record,36);if(version>8)return fail("Unsupported MOBI version");
    // KF8 text is the XHTML files in reading order, followed by separate CSS
    // and SVG flows. FDST gives the end of the first flow: the readable text.
    if(!metadataOnly&&version==8&&length>=184&&be32(record,196)>1){
      const size_t fdst=be32(record,192);std::string flows;
      if(fdst>records&&fdst<count&&off[fdst+1]-off[fdst]>=20&&readAt(file.get(),off[fdst],20,flows)&&flows.starts_with("FDST")&&be32(flows,12)==0&&be32(flows,16))textEnd=std::min<size_t>(limit,be32(flows,16));
    }
    if(!metadataOnly&&compression==17480){
      if(length<104||be32(record,112)<=records||!huff.load(file.get(),off,be32(record,112),be32(record,116)))return fail("Malformed HUFF/CDIC dictionary");
    }
    if(version>=5&&length>=228)flags=be16(record,242);
    if(length>=76){const size_t a=be32(record,84),n=be32(record,88);if(a<=record.size()&&n<=record.size()-a)book.title=metadataText(std::string_view(record).substr(a,n),book.encoding,1024);}
    if(length>=96){const size_t first=be32(record,108);if(first>records&&first<count)book.firstImage=first;}
    if(length>=116&&(be32(record,128)&64)){
      const size_t e=16+length;if(record.size()-e>=12&&record.compare(e,4,"EXTH")==0){
        const size_t bytes=be32(record,e+4),entries=be32(record,e+8);
        if(bytes>=12&&bytes<=record.size()-e&&entries<=4096){size_t a=e+12,end=e+bytes;
          for(size_t i=0;i<entries&&end-a>=8;++i){const unsigned type=be32(record,a);const size_t n=be32(record,a+4);if(n<8||n>end-a)break;
            const auto value=std::string_view(record).substr(a+8,n-8);const auto text=[&]{return metadataText(value,book.encoding);};
            switch(type){case 100:{const auto author=text();if(!author.empty()&&book.author.size()+author.size()+2<=1024){if(!book.author.empty())book.author+="; ";book.author+=author;}break;}
              case 101:book.publisher=text();break;case 103:book.description=text();break;case 104:book.isbn=text();break;case 113:book.asin=text();break;
              case 201:if(value.size()==4)cover=be32(value,0);break;case 202:if(value.size()==4)thumb=be32(value,0);break;
              case 503:{const auto title=text();if(!title.empty())book.title=title;break;}case 524:book.language=metadataText(value,book.encoding,48);break;}
            a+=n;
          }
        }
      }
    }
  } else {auto name=std::string_view(h).substr(0,32);name=name.substr(0,name.find('\0'));book.title=metadataText(name,validUtf8(name)?65001:1252,1024);}
  if(book.title.empty()){const auto slash=path.find_last_of('/');book.title=path.substr(slash==path.npos?0:slash+1);const auto dot=book.title.find_last_of('.');if(dot!=book.title.npos)book.title.resize(dot);}
  if(book.firstImage){
    // A declared EXTH cover is preferred. Old generators omit it; the first image is then a reasonable shelf thumbnail.
    for(size_t rel:{cover,thumb,size_t(0)})if(rel<count-book.firstImage){
      const size_t i=book.firstImage+rel,n=off[i+1]-off[i];std::string sig;
      if(n>=8&&n<=maxImage&&readAt(file.get(),off[i],8,sig)&&imageType(sig)){
        book.hasCover=true;book.coverIndex=rel+1;if(artwork)(void)imageBytes(file.get(),book,book.coverIndex,book.cover);break;}
    }
  }
  if(metadataOnly)return true;
  if(compression==17480&&!book.html)return fail("HUFF/CDIC requires MOBI header");
  if(!spool)book.text.reserve(std::min(expected,textEnd));
  // The declared text length is often slightly wrong in old files. The records
  // are authoritative; only the import limit and KF8 flow end are enforced.
  size_t written=0;std::string decoded;decoded.reserve(4096);
  for(size_t i=1;i<=records&&written<textEnd;++i){const size_t n=off[i+1]-off[i];if(n>maxRecord||!readAt(file.get(),off[i],n,record))return fail("Invalid text record");
    std::string_view data(record);if(!trimExtras(data,flags))return fail("Malformed MOBI trailing data");
    if(compression==2){if(!decodeRecord(data,decoded))return fail("Malformed PalmDOC compression");data=decoded;}
    else if(compression==17480){if(!huff.decode(data,decoded))return fail("Malformed HUFF/CDIC text");data=decoded;}
    if(data.size()>64*1024)return fail("Oversized text record");
    if(textEnd==limit&&data.size()>limit-written)return fail("Decoded text exceeds import limit");
    const auto part=data.substr(0,textEnd-written);
    if(spool){if(std::fwrite(part.data(),1,part.size(),spool)!=part.size())return fail("Cannot write decoded text cache");}else book.text.append(part);
    written+=part.size();
  }
  if(!written)return fail("Empty ebook text");
  if(!book.html&&!spool)book.encoding=validUtf8(book.text)?65001:1252;
  if(spool&&std::fflush(spool)!=0)return fail("Cannot flush decoded text cache");
  return true;
}
} // namespace books::mobipkg
