// SPDX-License-Identifier: MIT
#pragma once

#include "ConnectedHttp.hpp"
#include "UiLanguage.hpp"

#include <ContainerParser.h>
#include <ZipFile.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace books {
inline constexpr char userGuideLabel[]="User Guide";
inline constexpr char userGuideSubtitle[]="Q2 Pod";
inline constexpr char userGuideNoLink[]="Wi-Fi is off";  // a menu text, translated
inline constexpr size_t userGuideMaxBytes=32u*1024u*1024u;

inline bool validUserGuideEpub(const std::string& path) {
  struct stat info{};
  if(lstat(path.c_str(),&info)!=0 || !S_ISREG(info.st_mode) ||
     info.st_size<32 || info.st_size>static_cast<off_t>(userGuideMaxBytes))return false;
  ZipFile zip(path);
  size_t size=0;
  constexpr char mime[]="application/epub+zip";
  if(!zip.getInflatedFileSize("mimetype",&size) || size!=sizeof(mime)-1)return false;
  const std::unique_ptr<uint8_t,decltype(&std::free)> type(
      zip.readFileToMemory("mimetype",&size,false),&std::free);
  if(!type || size!=sizeof(mime)-1 || std::memcmp(type.get(),mime,size)!=0)return false;
  constexpr char containerPath[]="META-INF/container.xml";
  if(!zip.getInflatedFileSize(containerPath,&size) || !size || size>256u*1024u)return false;
  ContainerParser container(size);
  return container.setup() && zip.readFileToStream(containerPath,container,512) &&
      !container.fullPath.empty() && zip.getInflatedFileSize(container.fullPath.c_str(),&size) && size>0;
}

// Preserve the cached EPUB's mtime when GitHub serves the same file, so the
// reader can reuse its existing pagination.
inline bool sameUserGuide(const std::string& cached,const std::string& fresh) {
  struct stat a{},b{};
  if(lstat(cached.c_str(),&a)!=0 || !S_ISREG(a.st_mode) ||
     stat(fresh.c_str(),&b)!=0 || a.st_size!=b.st_size)return false;
  FILE* oldFile=std::fopen(cached.c_str(),"rb");
  if(!oldFile)return false;
  FILE* newFile=std::fopen(fresh.c_str(),"rb");
  bool same=newFile!=nullptr;
  std::array<char,4096> oldBytes{},newBytes{};
  for(off_t left=a.st_size;same && left>0;) {
    const size_t count=static_cast<size_t>(std::min<off_t>(left,oldBytes.size()));
    same=std::fread(oldBytes.data(),1,count,oldFile)==count &&
        std::fread(newBytes.data(),1,count,newFile)==count &&
        std::memcmp(oldBytes.data(),newBytes.data(),count)==0;
    left-=static_cast<off_t>(count);
  }
  if(newFile)std::fclose(newFile);
  std::fclose(oldFile);
  return same;
}

// The installed Q2 Pod, as "<version>-<player size>"; empty when unknown.
// Firmware exports no version to card apps, but its player holds the
// User-Agent it sends, "Q2Pod/2.1.1 (https...", near the end of the file, so
// this reads back from there. The size tells a beta or a local build from the
// release of the same version. BOOKS_FIRMWARE_PLAYER is for tests.
inline std::string installedQ2PodVersion() {
  const char* env=std::getenv("BOOKS_FIRMWARE_PLAYER");
  const int fd=open(env && *env?env:"/release/bin/demo",O_RDONLY|O_CLOEXEC);
  if(fd<0)return {};
  struct stat info{};
  std::string version;
  if(fstat(fd,&info)==0 && S_ISREG(info.st_mode) && info.st_size<=64*1024*1024) {
    constexpr std::string_view marker="Q2Pod/";
    constexpr off_t block=32*1024,overlap=64;  // overlap: a match across two blocks
    std::string bytes;
    for(off_t end=info.st_size;end>0 && version.empty() && !httpAborted();) {
      const off_t start=std::max<off_t>(0,end-block);
      bytes.resize(static_cast<size_t>(std::min<off_t>(info.st_size,end+overlap)-start));
      if(pread(fd,bytes.data(),bytes.size(),start)!=static_cast<ssize_t>(bytes.size()))break;
      for(size_t at=bytes.find(marker);at!=std::string::npos;at=bytes.find(marker,at+1)) {
        const size_t from=at+marker.size();
        const size_t to=bytes.find_first_not_of("0123456789.",from);
        if(to!=std::string::npos && to>from && to-from<=16 && bytes.compare(to,2," (")==0) {
          version=bytes.substr(from,to-from)+"-"+std::to_string(info.st_size);
          break;
        }
      }
      end=start;
    }
  }
  close(fd);
  return version;
}

// What is known of the cached guide: the server's validator, and the Q2 Pod
// it was last checked on. The file's size ties the record to the EPUB; its
// mtime can't, as a FAT card's times move with the time zone.
struct UserGuideStamp {
  std::string firmware,etag;
};

// <path>.etag is "<size> <firmware>\n<etag>\n". Up to v2.1.10 the second word
// was the mtime, which matches no firmware: such a guide is checked once, by
// its etag, without a download when it hasn't changed.
inline UserGuideStamp cachedUserGuideStamp(const std::string& path) {
  struct stat info{};
  if(lstat(path.c_str(),&info)!=0 || !S_ISREG(info.st_mode))return {};
  FILE* file=std::fopen((path+".etag").c_str(),"rb");
  if(!file)return {};
  char first[96]{},second[260]{};
  const bool read=std::fgets(first,sizeof(first),file) &&
      std::fgets(second,sizeof(second),file) && std::fgetc(file)==EOF;
  std::fclose(file);
  std::string head(first),tag(second);
  const auto size=std::to_string(info.st_size)+" ";
  if(!read || head.rfind(size,0)!=0 || head.back()!='\n' || tag.empty() || tag.back()!='\n')return {};
  head.pop_back();
  tag.pop_back();
  if(!tag.empty() && !validHttpEtag(tag))return {};
  return {head.substr(size.size()),tag};
}

inline void saveUserGuideStamp(const std::string& path,const UserGuideStamp& stamp) {
  struct stat info{};
  if(stat(path.c_str(),&info)!=0)return;
  const int fd=open((path+".etag").c_str(),O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0)return;
  if(FILE* file=fdopen(fd,"wb")) {
    std::fprintf(file,"%lld %s\n%s\n",static_cast<long long>(info.st_size),
                 stamp.firmware.empty()?"-":stamp.firmware.c_str(),
                 validHttpEtag(stamp.etag)?stamp.etag.c_str():"");
    std::fclose(file);
  } else close(fd);
}

inline std::string userGuidePath() {return uiStateDir()+"/Q2 Pod User Guide.epub";}

// The cached guide was already checked on the installed Q2 Pod. Q2 Pod
// publishes a release's guide before the release itself, so it needs no
// network until the firmware changes.
inline bool userGuideCurrent(const std::string& path,const std::string& firmware) {
  return !firmware.empty() && cachedUserGuideStamp(path).firmware==firmware &&
      validUserGuideEpub(path);
}

inline HttpResponse downloadUserGuideEpub(const HttpSink& sink,const std::string& etag) {
  std::map<std::string,std::string> headers;
  if(!etag.empty())headers.emplace("If-None-Match",etag);
  return httpsRequest(std::string("https://github.com")+q2PodGuideAssetPath,
      sink,userGuideMaxBytes,"GET",{},headers,0,true);
}

// Opens the cached guide as it is while it is current for the installed
// firmware. Otherwise asks the server, where a 304 response leaves the cached
// EPUB untouched. Offline, or on any failure, the last good download opens.
inline std::string openUserGuide(std::string& error,
    HttpResponse (*download)(const HttpSink&,const std::string&)=downloadUserGuideEpub) {
  const auto dir=uiStateDir();
  const auto path=userGuidePath();
  const auto firmware=installedQ2PodVersion();
  error.clear();
  if(userGuideCurrent(path,firmware))return path;
  const bool cached=validUserGuideEpub(path);
  const std::string etag=cached?cachedUserGuideStamp(path).etag:std::string();
  std::string temporary;
  struct TempFile {
    const std::string& path;
    ~TempFile(){if(!path.empty())unlink(path.c_str());}
  } cleanup{temporary};
  FILE* file=nullptr;
  bool writeFailed=false;
  const auto response=download([&](const char* data,size_t length) {
    if(!file) {
      (void)mkdir(dir.c_str(),0755);
      std::string name=path+".part-XXXXXX";
      const int fd=mkstemp(name.data());
      if(fd<0) {writeFailed=true;return false;}
      temporary=std::move(name);
      file=fdopen(fd,"wb");
      if(!file) {close(fd);writeFailed=true;return false;}
    }
    writeFailed=std::fwrite(data,1,length,file)!=length;
    return !writeFailed;
  },etag);
  if(file) {
    if(response.ok() && (std::fflush(file)!=0 || fsync(fileno(file))!=0))writeFailed=true;
    if(std::fclose(file)!=0)writeFailed=true;
  }
  if(response.status==304 && response.error.empty() && !etag.empty()) {
    saveUserGuideStamp(path,{firmware,etag});
    return path;
  }
  if(writeFailed || httpAborted())error="Cannot save userguide";
  else if(response.error==userGuideNoLink)error=response.error;
  else if(!response.ok() || response.status!=200)error="Userguide unavailable";
  else if(!validUserGuideEpub(temporary))error="Invalid userguide";
  else if(cached && sameUserGuide(path,temporary)) {
    saveUserGuideStamp(path,{firmware,response.etag});
    return path;
  } else if((unlink((path+".etag").c_str())==0 || errno==ENOENT) &&
            std::rename(temporary.c_str(),path.c_str())==0) {
    saveUserGuideStamp(path,{firmware,response.etag});
    return path;
  } else error="Cannot save userguide";
  return cached?path:std::string();
}
}  // namespace books
