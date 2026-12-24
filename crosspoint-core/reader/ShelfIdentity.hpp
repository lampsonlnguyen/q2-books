// SPDX-License-Identifier: MIT
#pragma once
// Parse two unsigned file-identity fields without glibc's C23 scanf/strto*
// entry points: Q2's stock MIPS glibc predates __isoc23_* symbols.
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

namespace books {
inline bool parseIdentityNumber(const char*& p,unsigned long long& value) {
  if(*p<'0'||*p>'9')return false;
  unsigned long long parsed=0;
  do {
    const unsigned digit=static_cast<unsigned>(*p-'0');
    if(parsed>(ULLONG_MAX-digit)/10)return false;
    parsed=parsed*10+digit;
    ++p;
  } while(*p>='0'&&*p<='9');
  value=parsed;
  return true;
}
inline bool parseShelfIdentityHeader(const char* line,const char* magic,
                                    unsigned long long& size,
                                    unsigned long long& modified) {
  const size_t len=std::strlen(magic);
  if(std::strncmp(line,magic,len)!=0 || line[len]!=' ')return false;
  const char* p=line+len+1;
  if(!parseIdentityNumber(p,size)||*p!=' ')return false;
  ++p;
  if(!parseIdentityNumber(p,modified))return false;
  return *p=='\n'||*p=='\0';
}
// Whether a cache file belongs to this exact book file. |body| then gets the
// file after its header line and the bytes left in it, to judge its shape
// without reading it all.
template<class Body>
inline bool shelfCacheCurrent(const std::string& book,const std::string& cache,
                              const char* magic,Body body) {
  struct stat source{},cached{};
  if(::stat(book.c_str(),&source)!=0 || !S_ISREG(source.st_mode))return false;
  FILE* f=std::fopen(cache.c_str(),"rb");
  if(!f)return false;
  char buffer[256];
  std::setvbuf(f,buffer,_IOFBF,sizeof(buffer));  // the header and a few bytes, not a page
  char header[128]{};
  unsigned long long bytes=0,modified=0;
  bool ok=::fstat(fileno(f),&cached)==0 && std::fgets(header,sizeof(header),f) &&
      parseShelfIdentityHeader(header,magic,bytes,modified) &&
      bytes==static_cast<unsigned long long>(source.st_size) &&
      modified==static_cast<unsigned long long>(source.st_mtime);
  if(ok) {
    const uint64_t used=std::strlen(header),size=static_cast<uint64_t>(cached.st_size);
    ok=size>=used && body(f,size-used);
  }
  std::fclose(f);
  return ok;
}
} // namespace books
