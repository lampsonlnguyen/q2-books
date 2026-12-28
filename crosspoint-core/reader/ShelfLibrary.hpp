// SPDX-License-Identifier: MIT
#pragma once
// Bounded recursive /Books discovery. Never traverse symlinked directories
// on removable media, and never load EPUB contents to enumerate the library.
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <ctime>
#include <cstdint>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace books {
struct ShelfEntry {
  std::string path;
  std::string label;
  std::time_t modified=0;
  uint64_t bytes=0;
};

struct ShelfScanLimits {
  // M4: a large library. 4000 entries are about 1 MB of RAM; their titles
  // and covers stay on the card until a row is drawn.
  size_t maxBooks=4000;
  size_t maxFolders=1024;
  size_t maxDepth=5;  // Books/<dir1>/.../<dir5>/
};
inline bool hasBookSuffix(std::string_view name,std::string_view suffix) {
  if(name.size()<=suffix.size())return false;
  name.remove_prefix(name.size()-suffix.size());
  for(size_t i=0;i<suffix.size();++i)
    if(std::tolower(static_cast<unsigned char>(name[i]))!=suffix[i])return false;
  return true;
}
inline bool isEpubFilename(std::string_view name) {return hasBookSuffix(name,".epub");}
inline bool isTxtFilename(std::string_view name) {return hasBookSuffix(name,".txt");}
inline bool isHtmlFilename(std::string_view name) {
  return hasBookSuffix(name,".html") || hasBookSuffix(name,".htm");
}
inline bool isMarkdownFilename(std::string_view name) {return hasBookSuffix(name,".md");}
inline bool isMobiFilename(std::string_view name) {return hasBookSuffix(name,".mobi") || hasBookSuffix(name,".prc");}
// PRC is also used for Palm applications: inspect only the fixed database header.
inline bool isPalmEbookFile(const std::string& path) {
  const int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
  if(fd<0)return false;
  char h[78];
  struct stat st{};
  const bool ok=::fstat(fd,&st)==0 && S_ISREG(st.st_mode) &&
    ::read(fd,h,sizeof h)==static_cast<ssize_t>(sizeof h);
  ::close(fd);
  if(!ok || (static_cast<unsigned char>(h[33])&1))return false;
  const std::string_view kind(h+60,8);
  return kind=="BOOKMOBI" || kind=="TEXtREAd";
}
inline bool isBookFilename(std::string_view name) {
  return isEpubFilename(name) || isTxtFilename(name) || isHtmlFilename(name) || isMarkdownFilename(name) || isMobiFilename(name);
}
inline std::vector<ShelfEntry> scanCardBooks(
    const std::string& root,const ShelfScanLimits limits={}) {
  std::vector<ShelfEntry> books;
  if(root.empty() || root.size()>1000 || !limits.maxBooks ||
     !limits.maxFolders)return books;
  struct Folder {std::string path;size_t depth;};
  std::vector<Folder> pending{{root,0}};
  size_t discoveredFolders=0;
  // Do not follow symbolic links (including root) or special files.
  struct stat rootInfo{};
  if(lstat(root.c_str(),&rootInfo)!=0 || !S_ISDIR(rootInfo.st_mode))
    return books;
  for(size_t next=0;next<pending.size() && books.size()<limits.maxBooks;++next) {
    const Folder& folder=pending[next];
    DIR* dir=opendir(folder.path.c_str());
    if(!dir)continue;
    std::vector<Folder> nested;
    for(dirent* entry;(entry=readdir(dir))!=nullptr;) {
      if(entry->d_name[0]=='.')continue;
      const std::string filename(entry->d_name);
      if(filename.size()>240)continue;
      const std::string path=folder.path+"/"+filename;
      if(path.size()>1000)continue;
      // The directory names each entry's kind: of 4,000 entries on a FAT card,
      // only books and unnamed kinds are worth a lookup, and that one from the
      // open folder rather than down the whole path again.
      if(entry->d_type==DT_LNK || (entry->d_type==DT_REG && !isBookFilename(filename)))continue;
      struct stat st{};
      if(entry->d_type==DT_DIR)st.st_mode=S_IFDIR;
      else if(fstatat(dirfd(dir),entry->d_name,&st,AT_SYMLINK_NOFOLLOW)!=0)continue;
      if(S_ISDIR(st.st_mode)) {
        if(folder.depth<limits.maxDepth &&
           discoveredFolders+nested.size()<limits.maxFolders)
          nested.push_back({path,folder.depth+1});
        continue;
      }
      if(!S_ISREG(st.st_mode) || !isBookFilename(filename) ||
         books.size()>=limits.maxBooks)continue;
      if(isMobiFilename(filename) && !isPalmEbookFile(path))continue;
      const size_t extension=filename.size()-filename.rfind('.');
      books.push_back({path,filename.substr(0,filename.size()-extension),st.st_mtime,static_cast<uint64_t>(st.st_size)});
    }
    closedir(dir);
    std::sort(nested.begin(),nested.end(),
      [](const Folder& a,const Folder& b){return a.path<b.path;});
    discoveredFolders+=nested.size();
    pending.insert(pending.end(),nested.begin(),nested.end());
  }
  std::sort(books.begin(),books.end(),
    [](const ShelfEntry& a,const ShelfEntry& b){
      const size_t count=std::min(a.label.size(),b.label.size());
      for(size_t i=0;i<count;++i) {
        const auto aa=static_cast<unsigned char>(
          std::tolower(static_cast<unsigned char>(a.label[i])));
        const auto bb=static_cast<unsigned char>(
          std::tolower(static_cast<unsigned char>(b.label[i])));
        if(aa!=bb)return aa<bb;
      }
      return a.label.size()!=b.label.size()?
        a.label.size()<b.label.size():a.path<b.path;
    });
  return books;
}
} // namespace books
