// SPDX-License-Identifier: MIT
#pragma once
// A small bounded JSON reader for server answers: a depth and a value limit,
// UTF-8 out (surrogate pairs joined), and no exceptions.
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace books {
struct JsonValue {
  enum class Type {Null,Bool,Number,String,Array,Object};
  Type type=Type::Null;
  double number=0;  // and a Bool's 0 or 1
  std::string text;
  std::vector<JsonValue> items;     // an Array's values, or an Object's
  std::vector<std::string> keys;    // an Object's, beside |items|
  const JsonValue* get(std::string_view key) const {
    for(size_t i=0;i<keys.size();++i)if(keys[i]==key)return &items[i];
    return nullptr;
  }
  std::string string(std::string_view key) const {
    const auto* v=get(key);
    return v && v->type==Type::String?v->text:std::string();
  }
  // An integer from 0 to 2^31-1, or |fallback|.
  int integer(std::string_view key,int fallback=-1) const {
    const auto* v=get(key);
    if(!v || v->type!=Type::Number || !(v->number>=0) || v->number>2147483647. ||
       v->number!=std::floor(v->number))return fallback;
    return static_cast<int>(v->number);
  }
};

class JsonReader {
  std::string_view in_;
  size_t at_=0,left_;
  static constexpr int maxDepth=32;
  void space() {
    while(at_<in_.size() && (in_[at_]==' '||in_[at_]=='\t'||in_[at_]=='\n'||in_[at_]=='\r'))++at_;
  }
  bool take(char c) {
    space();
    if(at_>=in_.size() || in_[at_]!=c)return false;
    ++at_;return true;
  }
  bool word(std::string_view w) {
    if(in_.substr(at_,w.size())!=w)return false;
    at_+=w.size();return true;
  }
  bool hex(uint32_t& out) {
    if(in_.size()-at_<4)return false;
    out=0;
    for(int i=0;i<4;++i) {
      const char c=in_[at_++];
      const int d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
      if(d<0)return false;
      out=out*16+static_cast<uint32_t>(d);
    }
    return true;
  }
  static void put(std::string& s,uint32_t c) {
    if(c<0x80)s+=static_cast<char>(c);
    else if(c<0x800){s+=static_cast<char>(0xc0|(c>>6));s+=static_cast<char>(0x80|(c&63));}
    else if(c<0x10000){s+=static_cast<char>(0xe0|(c>>12));s+=static_cast<char>(0x80|((c>>6)&63));s+=static_cast<char>(0x80|(c&63));}
    else {s+=static_cast<char>(0xf0|(c>>18));s+=static_cast<char>(0x80|((c>>12)&63));s+=static_cast<char>(0x80|((c>>6)&63));s+=static_cast<char>(0x80|(c&63));}
  }
  bool string(std::string& out) {
    if(!take('"'))return false;
    while(at_<in_.size()) {
      const char c=in_[at_++];
      if(c=='"')return true;
      if(static_cast<unsigned char>(c)<0x20)return false;
      if(c!='\\'){out+=c;continue;}
      if(at_>=in_.size())return false;
      switch(in_[at_++]) {
        case '"':out+='"';break;case '\\':out+='\\';break;case '/':out+='/';break;
        case 'b':out+='\b';break;case 'f':out+='\f';break;case 'n':out+='\n';break;
        case 'r':out+='\r';break;case 't':out+='\t';break;
        case 'u': {
          uint32_t cp=0,low=0;
          if(!hex(cp))return false;
          if(cp>=0xd800 && cp<0xdc00 && in_.substr(at_,2)=="\\u") {
            const size_t back=at_;
            at_+=2;
            if(!hex(low))return false;
            if(low>=0xdc00 && low<0xe000)cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
            else at_=back;
          }
          put(out,cp>=0xd800 && cp<0xe000?0xfffd:cp);
          break;
        }
        default:return false;
      }
    }
    return false;
  }
  bool value(JsonValue& out,int depth) {
    space();
    if(depth>maxDepth || at_>=in_.size() || left_==0)return false;
    --left_;
    using T=JsonValue::Type;
    const char c=in_[at_];
    if(c=='"'){out.type=T::String;return string(out.text);}
    if(c=='n')return word("null");
    if(c=='t'){out.type=T::Bool;out.number=1;return word("true");}
    if(c=='f'){out.type=T::Bool;return word("false");}
    if(c=='[' || c=='{') {
      const bool object=c=='{';
      const char close=object?'}':']';
      out.type=object?T::Object:T::Array;
      ++at_;
      if(take(close))return true;
      do {
        if(object) {
          out.keys.emplace_back();
          if(!string(out.keys.back()) || !take(':'))return false;
        }
        out.items.emplace_back();
        if(!value(out.items.back(),depth+1))return false;
      } while(take(','));
      return take(close);
    }
    size_t end=at_;
    while(end<in_.size() && (std::string_view("+-.eE").find(in_[end])!=std::string_view::npos ||
          (in_[end]>='0' && in_[end]<='9')))++end;
    if(end==at_ || end-at_>40 || (c!='-' && (c<'0' || c>'9')))return false;
    const std::string digits(in_.substr(at_,end-at_));
    char* stop=nullptr;
    out.type=T::Number;
    out.number=std::strtod(digits.c_str(),&stop);
    at_=end;
    return *stop==0 && std::isfinite(out.number);
  }
 public:
  JsonReader(std::string_view text,size_t maxValues):in_(text),left_(maxValues) {}
  bool read(JsonValue& out) {
    out={};
    if(!value(out,0))return false;
    space();
    return at_==in_.size();
  }
};
inline bool parseJson(std::string_view text,JsonValue& out,size_t maxValues=200000) {
  return JsonReader(text,maxValues).read(out);
}
} // namespace books
