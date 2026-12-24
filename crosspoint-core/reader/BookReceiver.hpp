// SPDX-License-Identifier: MIT
#pragma once
// Receives books over Wi-Fi while the reader shows "Receive books". It speaks
// the protocol of Q2 Pod's own Wi-Fi File Transfer page (thttpd, port 8888),
// so Koona Books' "Shanling Q2" add-on works with it unchanged. Books has a
// port of its own, 8890; that add-on may reach only 8888, so Books answers
// there too unless Q2 Pod's page has it, which then takes Koona's books itself.
//
//   GET  /list?path=      JSON: [{path, name, ctime, size}], a folder without
//                         size and with a trailing slash; 404 for no folder
//   GET  /download?path=  the file, 404 when there is none
//   POST /upload          a form: the field "path" (a folder), then files.
//                         200 saved, 400 path or name, 507 no room
//   GET  /                a small page to send books from any browser
//   GET  /reading-list.csv  the shelf as the CSV Koona Books imports
//
// Every path is /mnt/mmc/Books or a folder in it; nothing else on the card can
// be listed, read or written, and only book files are. There is no password
// (as on Q2 Pod's page), so it runs only while its screen is open. As there, a
// request must name the Q2 by its address in numbers (no DNS rebinding) and an
// upload must come from the Q2's own page or an app that says it does.
#include "ShelfLibrary.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <ifaddrs.h>
#include <map>
#include <mutex>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace books {
inline constexpr uint16_t receiverPort=8890;
inline constexpr uint16_t receiverKoonaPort=8888;
inline constexpr std::string_view receiverCard="/mnt/mmc";
inline constexpr uint64_t receiverMaxUpload=512ull*1024*1024;
inline constexpr uint64_t receiverReserve=8ull*1024*1024;  // left free on the card

// This Q2's address on the network in numbers, "" when Wi-Fi is off.
inline std::string localNetworkAddress() {
  ifaddrs* list=nullptr;
  if(::getifaddrs(&list)!=0)return {};
  std::string found;
  bool wireless=false;
  for(const auto* i=list;i;i=i->ifa_next) {
    if(!i->ifa_addr || i->ifa_addr->sa_family!=AF_INET || !(i->ifa_flags&IFF_UP) ||
       !(i->ifa_flags&IFF_RUNNING) || (i->ifa_flags&(IFF_LOOPBACK|IFF_POINTOPOINT)))continue;
    char text[INET_ADDRSTRLEN]{};
    const auto* address=reinterpret_cast<const sockaddr_in*>(i->ifa_addr);
    if(!::inet_ntop(AF_INET,&address->sin_addr,text,sizeof text))continue;
    const bool wlan=std::strncmp(i->ifa_name,"wlan",4)==0;
    if(found.empty() || (wlan && !wireless)) {found=text;wireless=wlan;}
  }
  ::freeifaddrs(list);
  return found;
}

// %XX and '+' decoded; false on a bad escape or a NUL.
inline bool receiverDecode(std::string_view text,std::string& out) {
  const auto digit=[](char c) {
    return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
  };
  out.clear();
  for(size_t i=0;i<text.size();++i) {
    if(text[i]=='+') {out+=' ';continue;}
    if(text[i]!='%') {out+=text[i];continue;}
    if(i+2>=text.size())return false;
    const int a=digit(text[i+1]),b=digit(text[i+2]);
    if(a<0 || b<0 || (a==0 && b==0))return false;
    out+=static_cast<char>(a*16+b);
    i+=2;
  }
  return true;
}
inline bool receiverUtf8(std::string_view text) {
  for(size_t i=0;i<text.size();) {
    const auto c=static_cast<unsigned char>(text[i]);
    const size_t n=c<0x80?1:c>=0xC2&&c<0xE0?2:c>=0xE0&&c<0xF0?3:c>=0xF0&&c<0xF5?4:0;
    if(!n || i+n>text.size())return false;
    for(size_t k=1;k<n;++k)if((static_cast<unsigned char>(text[i+k])&0xC0)!=0x80)return false;
    if(n==3 && ((c==0xE0 && static_cast<unsigned char>(text[i+1])<0xA0) ||
                (c==0xED && static_cast<unsigned char>(text[i+1])>0x9F)))return false;
    if(n==4 && ((c==0xF0 && static_cast<unsigned char>(text[i+1])<0x90) ||
                (c==0xF4 && static_cast<unsigned char>(text[i+1])>0x8F)))return false;
    i+=n;
  }
  return true;
}
// One folder or file name a FAT/exFAT card can hold; never one with a dot in
// front (hidden, "." and "..") or a dot or space at the end (FAT drops them).
inline bool receiverName(std::string_view name) {
  if(name.empty() || name.size()>240 || name.front()=='.' || name.back()=='.' ||
     name.back()==' ' || !receiverUtf8(name))return false;
  for(unsigned char c:name)if(c<0x20 || c==0x7f || std::strchr("/\\:*?\"<>|",c))return false;
  return true;
}
// A path as the add-on writes it ("/mnt/mmc/Books/Author") to the names below
// the card. False for anything that is not a plain path on the card.
inline bool receiverPath(std::string_view path,std::vector<std::string>& parts) {
  parts.clear();
  if(path.size()>1000 || path.substr(0,receiverCard.size())!=receiverCard)return false;
  path.remove_prefix(receiverCard.size());
  if(!path.empty() && path.front()!='/')return false;
  while(!path.empty()) {
    const size_t at=path.find_first_not_of('/');
    if(at==std::string_view::npos)break;
    path.remove_prefix(at);
    const auto part=path.substr(0,path.find('/'));
    if(!receiverName(part) || parts.size()>=8)return false;
    parts.emplace_back(part);
    path.remove_prefix(part.size());
  }
  return true;
}
inline std::string receiverJson(std::string_view text) {
  static const char hex[]="0123456789abcdef";
  std::string out="\"";
  for(unsigned char c:text) {
    if(c=='"' || c=='\\') {out+='\\';out+=static_cast<char>(c);}
    else if(c<0x20) {out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}
    else out+=static_cast<char>(c);
  }
  return out+"\"";
}
// "192.168.1.30:8890": four numbers and the port, never a name.
inline bool receiverHost(std::string_view host,uint16_t port) {
  const auto colon=host.find(':');
  const auto address=host.substr(0,colon);
  if(colon==std::string_view::npos?port!=80:host.substr(colon+1)!=std::to_string(port))return false;
  in_addr parsed{};
  return address.size()<INET_ADDRSTRLEN && ::inet_pton(AF_INET,std::string(address).c_str(),&parsed)==1;
}

struct ReceiverStatus {
  std::string file;         // the book arriving now, "" between books
  std::string lastPath;     // the last one saved, as a path on this card
  uint64_t bytes=0,total=0; // of the upload running
  unsigned saved=0;         // books saved since the start
  std::string problem;      // the last upload refused, and why
  std::chrono::steady_clock::time_point lastRequest{};
};

class BookReceiver {
 public:
  // |booksRoot| is the card's Books folder. |list| answers /reading-list.csv.
  // |koonaPort| 0: none.
  BookReceiver(std::string booksRoot,std::function<std::string()> list={},uint16_t port=receiverPort,
               uint16_t koonaPort=receiverKoonaPort):
      root_(std::move(booksRoot)),list_(std::move(list)),port_(port),koonaPort_(koonaPort) {
    while(root_.size()>1 && root_.back()=='/')root_.pop_back();
    const auto slash=root_.rfind('/');
    folder_=slash==std::string::npos?root_:root_.substr(slash+1);
  }
  ~BookReceiver() {stop();}
  BookReceiver(const BookReceiver&)=delete;
  BookReceiver& operator=(const BookReceiver&)=delete;

  bool start(std::string& error) {
    if(::mkdir(root_.c_str(),0755)!=0 && errno!=EEXIST) {error="Books directory unavailable";return false;}
    rootFd_=::open(root_.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(rootFd_<0) {error="Books directory unavailable";return false;}
    sweep();
    listen_=openPort(port_);
    if(listen_<0) {error="Cannot open port 8890";closeAll();return false;}
    port_=localPort(listen_);
    if(koonaPort_)koonaListen_=openPort(koonaPort_);  // taken: Q2 Pod's page answers there
    quit_=false;
    thread_=std::thread([this]{run();});
    return true;
  }
  // Ends within a quarter second; an upload cut off leaves nothing behind.
  void stop() {
    quit_=true;
    if(thread_.joinable())thread_.join();
    closeAll();
  }
  uint16_t port() const {return port_;}
  // Koona Books' port is Q2 Pod's own page: its books do not pass through here.
  bool koonaElsewhere() const {return koonaPort_ && koonaListen_<0;}
  // Rises whenever status() has something new to show.
  unsigned version() const {return version_.load();}
  ReceiverStatus status() const {
    const std::lock_guard<std::mutex> hold(lock_);
    return status_;
  }

 private:
  using Clock=std::chrono::steady_clock;
  static constexpr std::string_view partPrefix=".books-receive-";
  struct Request {
    std::string method,path,query;
    std::map<std::string,std::string> headers;
    uint64_t length=0;
  };
  struct Fd {
    int fd=-1;
    explicit Fd(int value=-1):fd(value) {}
    ~Fd() {if(fd>=0)::close(fd);}
    Fd(const Fd&)=delete;
    Fd& operator=(const Fd&)=delete;
  };

  std::string root_,folder_;
  std::function<std::string()> list_;
  uint16_t port_,koonaPort_;
  int rootFd_=-1,listen_=-1,koonaListen_=-1;
  std::atomic<bool> quit_{false};
  std::atomic<unsigned> version_{0};
  mutable std::mutex lock_;
  ReceiverStatus status_;
  std::thread thread_;
  // The connection served now, and what was read from it but not used yet.
  int peer_=-1;
  std::array<char,16384> buffer_{};
  size_t begin_=0,end_=0;
  Clock::time_point stall_{},paint_{};
  uint64_t left_=0;    // of the request's body

  void closeAll() {
    for(int* fd:{&listen_,&koonaListen_,&rootFd_}) {if(*fd>=0)::close(*fd);*fd=-1;}
  }
  static int openPort(uint16_t port) {
    const int fd=::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    const int yes=1;
    sockaddr_in at{};
    at.sin_family=AF_INET;at.sin_port=htons(port);at.sin_addr.s_addr=htonl(INADDR_ANY);
    if(fd<0)return -1;
    if(::setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes)==0 &&
       ::bind(fd,reinterpret_cast<const sockaddr*>(&at),sizeof at)==0 && ::listen(fd,8)==0)return fd;
    ::close(fd);
    return -1;
  }
  static uint16_t localPort(int fd) {
    sockaddr_in at{};
    socklen_t size=sizeof at;
    return ::getsockname(fd,reinterpret_cast<sockaddr*>(&at),&size)==0?ntohs(at.sin_port):0;
  }
  template<class F> void update(F change) {
    {
      const std::lock_guard<std::mutex> hold(lock_);
      change(status_);
    }
    ++version_;
  }
  // A power loss in the middle of an upload leaves its temporary file.
  void sweep() const {
    DIR* dir=::opendir(root_.c_str());
    if(!dir)return;
    while(const dirent* entry=::readdir(dir))
      if(std::string_view(entry->d_name).substr(0,partPrefix.size())==partPrefix)
        (void)::unlinkat(rootFd_,entry->d_name,0);
    ::closedir(dir);
  }
  void run() {
    while(!quit_) {
      pollfd ready[2]{{listen_,POLLIN,0},{koonaListen_,POLLIN,0}};  // poll skips -1
      if(::poll(ready,2,250)<=0)continue;
      for(const auto& door:ready) {
        if(quit_ || !(door.revents&POLLIN))continue;
        Fd peer(::accept4(door.fd,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK));
        if(peer.fd<0)continue;
        peer_=peer.fd;begin_=end_=0;left_=0;
        serve();
        peer_=-1;
      }
    }
  }
  void touch(int seconds) {stall_=Clock::now()+std::chrono::seconds(seconds);}
  bool waitFor(short what) {
    while(!quit_) {
      if(Clock::now()>=stall_)return false;
      pollfd ready{peer_,what,0};
      const int n=::poll(&ready,1,200);
      if(n>0)return true;
      if(n<0 && errno!=EINTR)return false;
    }
    return false;
  }
  bool fill() {
    if(begin_<end_)return true;
    while(waitFor(POLLIN)) {
      const ssize_t n=::recv(peer_,buffer_.data(),buffer_.size(),0);
      if(n>0) {begin_=0;end_=static_cast<size_t>(n);return true;}
      if(n==0)return false;
      if(errno!=EINTR && errno!=EAGAIN && errno!=EWOULDBLOCK)return false;
    }
    return false;
  }
  bool send(const char* data,size_t size) {
    while(size) {
      if(!waitFor(POLLOUT))return false;
      const ssize_t n=::send(peer_,data,size,MSG_NOSIGNAL);
      if(n<0) {
        if(errno==EINTR || errno==EAGAIN || errno==EWOULDBLOCK)continue;
        return false;
      }
      touch(15);
      data+=n;size-=static_cast<size_t>(n);
    }
    return true;
  }
  static const char* reason(int status) {
    switch(status) {
      case 200:return "OK";
      case 400:return "Bad Request";
      case 403:return "Forbidden";
      case 404:return "Not Found";
      case 405:return "Method Not Allowed";
      case 411:return "Length Required";
      case 413:return "Payload Too Large";
      case 415:return "Unsupported Media Type";
      case 431:return "Request Header Fields Too Large";
      case 507:return "Insufficient Storage";
      default:return "Error";
    }
  }
  bool head(int status,const std::string& type,uint64_t length,const std::string& more={}) {
    const std::string text="HTTP/1.1 "+std::to_string(status)+" "+reason(status)+
        "\r\nContent-Type: "+type+"\r\nContent-Length: "+std::to_string(length)+
        "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"+more+"\r\n";
    return send(text.data(),text.size());
  }
  void answer(int status,const std::string& body,const std::string& type="application/json; charset=utf-8",
              const std::string& more={}) {
    if(!head(status,type,body.size(),more) || !send(body.data(),body.size()))return;
    linger();
  }
  void refuse(int status,const char* why) {
    answer(status,"{\"error\":"+receiverJson(why)+"}");
  }
  // Closing a socket with unread input resets it, and the client may lose the
  // answer: take what is still coming, for a while.
  void linger() {
    (void)::shutdown(peer_,SHUT_WR);
    begin_=end_=0;
    touch(3);
    const auto last=Clock::now()+std::chrono::seconds(20);
    for(uint64_t taken=0;taken<receiverMaxUpload && Clock::now()<last && fill();) {
      taken+=end_-begin_;begin_=end_;
      touch(3);
    }
  }
  bool readRequest(Request& request,int& status) {
    status=400;
    touch(5);
    const auto last=Clock::now()+std::chrono::seconds(10);  // for the whole of it
    std::vector<std::string> lines;
    std::string line;
    size_t total=0;
    for(;;) {
      if(Clock::now()>=last || !fill()) {status=0;return false;}
      const char c=buffer_[begin_++];
      if(++total>16384) {status=431;return false;}
      if(c!='\n') {line+=c;continue;}
      if(!line.empty() && line.back()=='\r')line.pop_back();
      if(line.empty())break;
      lines.push_back(std::move(line));
      line.clear();
    }
    if(lines.empty())return false;
    const auto& first=lines.front();
    const auto a=first.find(' '),b=first.rfind(' ');
    if(a==std::string::npos || b<=a || first.compare(b+1,7,"HTTP/1.")!=0)return false;
    request.method=first.substr(0,a);
    std::string target=first.substr(a+1,b-a-1);
    if(target.empty() || target.front()!='/')return false;
    const auto mark=target.find('?');
    if(mark!=std::string::npos) {request.query=target.substr(mark+1);target.resize(mark);}
    request.path=target;
    for(size_t i=1;i<lines.size();++i) {
      const auto colon=lines[i].find(':');
      if(colon==std::string::npos)return false;
      std::string name=lines[i].substr(0,colon);
      for(char& c:name)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      const auto from=lines[i].find_first_not_of(" \t",colon+1);
      const auto to=lines[i].find_last_not_of(" \t");
      if(!request.headers.emplace(name,from==std::string::npos?std::string():
                                  lines[i].substr(from,to-from+1)).second &&
         (name=="host" || name=="content-length" || name=="referer"))return false;
    }
    if(request.headers.count("transfer-encoding")) {status=411;return false;}
    if(const auto at=request.headers.find("content-length");at!=request.headers.end()) {
      if(at->second.empty() || at->second.size()>12)return false;
      for(char c:at->second) {
        if(c<'0' || c>'9')return false;
        request.length=request.length*10+static_cast<unsigned>(c-'0');
      }
    }
    return true;
  }
  void serve() {
    Request request;
    int status=0;
    if(!readRequest(request,status)) {
      if(status)refuse(status,"bad request");
      return;
    }
    update([](ReceiverStatus& s) {s.lastRequest=Clock::now();});
    touch(15);
    const std::string host=request.headers["host"];
    if(!receiverHost(host,localPort(peer_)))return refuse(403,"use the address in numbers");
    if(request.method=="POST") {
      const std::string own="http://"+host+"/",referer=request.headers["referer"];
      if(referer.compare(0,own.size(),own)!=0)return refuse(403,"not from this page");
      if(request.path!="/upload" && request.path!="/cgi-bin/upload.cgi")return refuse(404,"not found");
      return upload(request);
    }
    if(request.method!="GET")return refuse(405,"method");
    if(request.path=="/" || request.path=="/index.html")
      return answer(200,page(),"text/html; charset=utf-8",
                    "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; "
                    "script-src 'unsafe-inline'; connect-src 'self'; form-action 'self'; frame-ancestors 'none'\r\n");
    if(request.path=="/reading-list.csv" && list_)
      return answer(200,list_(),"text/csv; charset=utf-8",
                    "Content-Disposition: attachment; filename=\"Reading list.csv\"\r\n");
    const bool listing=request.path=="/list" || request.path=="/cgi-bin/list.cgi";
    const bool download=request.path=="/download" || request.path=="/cgi-bin/download.cgi";
    if(!listing && !download)return refuse(404,"not found");
    std::string path;
    std::vector<std::string> parts;
    if(!queryPath(request.query,path) || !receiverPath(path,parts))return refuse(400,"path");
    if(listing)return sendList(parts);
    sendFile(parts);
  }
  static bool queryPath(std::string_view query,std::string& path) {
    bool found=false;
    while(!query.empty()) {
      const auto end=query.find('&');
      const auto item=query.substr(0,end);
      if(item.substr(0,5)=="path=") {
        if(found || !receiverDecode(item.substr(5),path))return false;
        found=true;
      }
      query=end==std::string_view::npos?std::string_view{}:query.substr(end+1);
    }
    return found;
  }
  // FAT ignores letter case, so "books" is the Books folder too.
  bool inBooks(const std::vector<std::string>& parts) const {
    return !parts.empty() && parts[0].size()==folder_.size() &&
        std::equal(folder_.begin(),folder_.end(),parts[0].begin(),[](unsigned char a,unsigned char b) {
          return std::tolower(a)==std::tolower(b);
        });
  }
  // A folder below Books, by descriptors that never follow a link.
  int openFolder(const std::vector<std::string>& parts,size_t count,bool create) const {
    int fd=::fcntl(rootFd_,F_DUPFD_CLOEXEC,3);
    for(size_t i=1;fd>=0 && i<count;++i) {
      if(create && ::mkdirat(fd,parts[i].c_str(),0755)!=0 && errno!=EEXIST) {::close(fd);return -1;}
      const int next=::openat(fd,parts[i].c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
      ::close(fd);
      fd=next;
    }
    return fd;
  }
  void sendList(const std::vector<std::string>& parts) {
    std::string out="[";
    const auto add=[&](const std::string& path,const std::string& name,const struct stat& st) {
      if(out.size()>1)out+=',';
      const bool dir=S_ISDIR(st.st_mode);
      out+="{\"path\":"+receiverJson(path+name+(dir?"/":""))+",\"name\":"+receiverJson(name)+
          ",\"ctime\":\""+std::to_string(static_cast<long long>(st.st_mtime))+"\"";
      if(!dir)out+=",\"size\":\""+std::to_string(static_cast<unsigned long long>(st.st_size))+"\"";
      out+='}';
    };
    struct stat st{};
    if(parts.empty()) {  // the card: only its Books folder is shown
      if(::fstat(rootFd_,&st)==0)add(std::string(receiverCard)+"/",folder_,st);
      return answer(200,out+"]");
    }
    if(!inBooks(parts))return refuse(404,"not found");
    const int fd=openFolder(parts,parts.size(),false);
    if(fd<0)return refuse(404,"not found");
    std::string base=std::string(receiverCard)+"/";
    for(const auto& part:parts)base+=part+"/";
    DIR* dir=::fdopendir(fd);
    if(!dir) {::close(fd);return refuse(404,"not found");}
    ::rewinddir(dir);
    size_t rows=0;
    while(const dirent* entry=::readdir(dir)) {
      if(quit_)break;
      const std::string name=entry->d_name;
      if(!receiverName(name) || ::fstatat(::dirfd(dir),name.c_str(),&st,AT_SYMLINK_NOFOLLOW)!=0)continue;
      if(!S_ISDIR(st.st_mode) && !(S_ISREG(st.st_mode) && isBookFilename(name)))continue;
      add(base,name,st);
      if(++rows>=4000)break;
    }
    ::closedir(dir);
    answer(200,out+"]");
  }
  void sendFile(const std::vector<std::string>& parts) {
    if(parts.size()<2 || !inBooks(parts) || !isBookFilename(parts.back()))return refuse(404,"not found");
    const Fd folder(openFolder(parts,parts.size()-1,false));
    if(folder.fd<0)return refuse(404,"not found");
    const Fd file(::openat(folder.fd,parts.back().c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
    struct stat st{};
    if(file.fd<0 || ::fstat(file.fd,&st)!=0 || !S_ISREG(st.st_mode))return refuse(404,"not found");
    std::string name;
    for(char c:parts.back())name+=static_cast<unsigned char>(c)<0x80?c:'_';
    if(!head(200,"application/octet-stream",static_cast<uint64_t>(st.st_size),
             "Content-Disposition: attachment; filename=\""+name+"\"\r\n"))return;
    std::array<char,16384> block;
    for(auto left=static_cast<uint64_t>(st.st_size);left;) {
      const ssize_t n=::read(file.fd,block.data(),static_cast<size_t>(std::min<uint64_t>(left,block.size())));
      if(n<=0 || !send(block.data(),static_cast<size_t>(n)))return;
      left-=static_cast<uint64_t>(n);
    }
    linger();
  }

  // ---- Uploads -------------------------------------------------------------
  bool bodyByte(char& c) {
    if(!left_ || !fill())return false;
    c=buffer_[begin_++];--left_;
    touch(15);
    return true;
  }
  bool bodyLine(std::string& line) {
    line.clear();
    char c=0;
    while(line.size()<2048 && bodyByte(c)) {
      if(c!='\n') {line+=c;continue;}
      if(!line.empty() && line.back()=='\r')line.pop_back();
      return true;
    }
    return false;
  }
  enum class Part {Ended,Cut,Refused};
  // A part's body up to |mark| ("\r\n--boundary"), which is taken too.
  template<class Sink> Part partBody(const std::string& mark,Sink sink) {
    std::string held;   // the start of a possible mark, not passed on yet
    std::string clean;
    clean.reserve(buffer_.size()+mark.size());
    for(;;) {
      if(!left_ || !fill())return Part::Cut;
      const size_t have=static_cast<size_t>(std::min<uint64_t>(end_-begin_,left_));
      held.append(buffer_.data()+begin_,have);
      const size_t at=held.find(mark);
      if(at!=std::string::npos) {
        // What follows the mark goes back to be read again.
        const size_t after=held.size()-at-mark.size();
        begin_+=have-after;left_-=have-after;
        return sink(held.data(),at)?Part::Ended:Part::Refused;
      }
      begin_+=have;left_-=have;
      touch(15);
      size_t keep=std::min(held.size(),mark.size()-1);
      while(keep && held.compare(held.size()-keep,keep,mark,0,keep)!=0)--keep;
      clean.assign(held,0,held.size()-keep);
      held.erase(0,held.size()-keep);
      if(!clean.empty() && !sink(clean.data(),clean.size()))return Part::Refused;
    }
  }
  static std::string parameter(const std::string& header,const std::string& name) {
    // ; name="value"   with \" inside, or %22 as browsers write a quote
    for(size_t at=header.find(';');at!=std::string::npos;) {
      size_t i=header.find_first_not_of("; \t",at);
      if(i==std::string::npos)break;
      const size_t eq=header.find('=',i);
      if(eq==std::string::npos)break;
      const std::string key=header.substr(i,eq-i);
      std::string value;
      i=eq+1;
      if(i<header.size() && header[i]=='"') {
        for(++i;i<header.size() && header[i]!='"';++i) {
          if(header[i]=='\\' && i+1<header.size() && (header[i+1]=='"' || header[i+1]=='\\'))++i;
          value+=header[i];
        }
        at=header.find(';',i);
      } else {
        at=header.find(';',i);
        value=header.substr(i,at==std::string::npos?at:at-i);
      }
      if(key==name)return value;
    }
    return {};
  }
  struct Refusal {int status=0;const char* why="";};
  void upload(const Request& request) {
    const auto type=request.headers.find("content-type");
    const std::string boundary=type==request.headers.end() || type->second.compare(0,19,"multipart/form-data")!=0?
        std::string():parameter(type->second,"boundary");
    if(boundary.empty() || boundary.size()>200)return refuse(400,"form");
    if(!request.length)return refuse(411,"length");
    if(request.length>receiverMaxUpload)return failed({413,"book too large"});
    struct statvfs space{};
    if(::fstatvfs(rootFd_,&space)!=0 || (space.f_flag&ST_RDONLY) ||
       static_cast<uint64_t>(space.f_bavail)*space.f_frsize<request.length+receiverReserve)
      return failed({507,"no room on the card"});
    if(const auto expect=request.headers.find("expect");expect!=request.headers.end()) {
      static constexpr char go[]="HTTP/1.1 100 Continue\r\n\r\n";
      if(!send(go,sizeof go-1))return;
    }
    left_=request.length;
    paint_={};
    std::string folder=std::string(receiverCard)+"/"+folder_,line;
    const std::string mark="\r\n--"+boundary;
    unsigned saved=0;
    if(!bodyLine(line) || line!="--"+boundary)return refuse(400,"form");
    for(;;) {
      std::string disposition;
      while(bodyLine(line) && !line.empty())
        if(line.size()>20 && ::strncasecmp(line.c_str(),"content-disposition:",20)==0)disposition=line;
      const std::string field=parameter(disposition,"name");
      std::string name=parameter(disposition,"filename");
      Part end;
      Refusal refusal;
      if(name.empty()) {
        std::string value;
        end=partBody(mark,[&](const char* data,size_t size) {
          if(value.size()+size>1000)return false;
          value.append(data,size);return true;
        });
        if(field=="path" && end==Part::Ended)folder=value;
        if(end==Part::Refused)refusal={400,"path"};
      } else end=receiveFile(folder,name,mark,request.length,refusal,saved);
      if(end==Part::Cut) {
        update([](ReceiverStatus& s) {s.file.clear();if(s.problem.empty())s.problem="Upload interrupted";});
        return;
      }
      if(end==Part::Refused)return failed(refusal);
      // After a mark: CRLF for another part, "--" at the end.
      char a=0,b=0;
      if(!bodyByte(a) || !bodyByte(b))return;
      if(a=='-' && b=='-')break;
      if(a!='\r' || b!='\n')return refuse(400,"form");
    }
    if(!saved)return refuse(400,"no file");
    answer(200,"{\"files\":"+std::to_string(saved)+"}");
  }
  void failed(const Refusal& refusal) {
    update([&](ReceiverStatus& s) {
      s.file.clear();
      s.problem=refusal.status==507?"The card is full":refusal.status==413?"Book too large":
          refusal.status==415?"Not a book Books can open":"Name or folder not accepted";
    });
    refuse(refusal.status,refusal.why);
  }
  Part receiveFile(const std::string& folder,std::string name,const std::string& mark,uint64_t total,
                   Refusal& refusal,unsigned& saved) {
    // Some browsers send a folder with the name.
    if(const auto slash=name.find_last_of("/\\");slash!=std::string::npos)name.erase(0,slash+1);
    std::vector<std::string> parts;
    if(!receiverPath(folder,parts) || !inBooks(parts) || parts.size()>1+ShelfScanLimits{}.maxDepth) {
      refusal={400,"folder"};return Part::Refused;
    }
    if(!receiverName(name)) {refusal={400,"name"};return Part::Refused;}
    if(!isBookFilename(name)) {refusal={415,"format"};return Part::Refused;}
    update([&](ReceiverStatus& s) {s.file=name;s.bytes=0;s.total=total;s.problem.clear();});
    const std::string temp=std::string(partPrefix)+std::to_string(::getpid())+".part";
    (void)::unlinkat(rootFd_,temp.c_str(),0);
    Fd out(::openat(rootFd_,temp.c_str(),O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0644));
    struct Temporary {
      int folder;std::string name;bool keep=false;
      ~Temporary() {if(!keep)(void)::unlinkat(folder,name.c_str(),0);}
    } temporary{rootFd_,temp};
    if(out.fd<0) {refusal={507,"cannot write"};return Part::Refused;}
    uint64_t bytes=0;
    std::string start;
    const Part end=partBody(mark,[&](const char* data,size_t size) {
      if(start.size()<512)start.append(data,std::min<size_t>(size,512-start.size()));
      for(size_t at=0;at<size;) {
        const ssize_t n=::write(out.fd,data+at,size-at);
        if(n<0 && errno==EINTR)continue;
        if(n<=0) {refusal={507,"no room on the card"};return false;}
        at+=static_cast<size_t>(n);
      }
      bytes+=size;
      if(Clock::now()>=paint_) {
        paint_=Clock::now()+std::chrono::milliseconds(400);
        update([&](ReceiverStatus& s) {s.bytes=bytes;});
      }
      return true;
    });
    if(end!=Part::Ended)return end;
    if(::fsync(out.fd)!=0) {refusal={507,"no room on the card"};return Part::Refused;}
    if(!looksLikeBook(name,start,root_+"/"+temp)) {refusal={415,"not a book"};return Part::Refused;}
    const Fd target(openFolder(parts,parts.size(),true));
    if(target.fd<0) {refusal={400,"folder"};return Part::Refused;}
    if(::renameat(rootFd_,temp.c_str(),target.fd,name.c_str())!=0) {
      refusal={errno==ENOSPC?507:400,"cannot save"};return Part::Refused;
    }
    temporary.keep=true;
    ++saved;
    std::string path=root_;
    for(size_t i=1;i<parts.size();++i)path+="/"+parts[i];
    path+="/"+name;
    update([&](ReceiverStatus& s) {s.file.clear();s.bytes=s.total=0;s.lastPath=path;++s.saved;});
    return Part::Ended;
  }
  static bool looksLikeBook(const std::string& name,const std::string& start,const std::string& file) {
    if(isEpubFilename(name))return start.compare(0,4,"PK\003\004",4)==0;
    if(isMobiFilename(name))return isPalmEbookFile(file);
    // UTF-16 text has NULs, after its byte order mark
    if(start.compare(0,2,"\xff\xfe")==0 || start.compare(0,2,"\xfe\xff")==0)return true;
    return !start.empty() && start.find('\0')==std::string::npos;
  }
  std::string page() const {
    std::string text=R"HTML(<!DOCTYPE html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Books on your Q2</title>
<style>
:root{color-scheme:light dark}
body{font:17px/1.5 system-ui,sans-serif;max-width:34rem;margin:2rem auto;padding:0 1rem}
h1{font-size:1.5rem}
label{display:block;border:2px dashed;border-radius:.6rem;padding:2rem 1rem;text-align:center;cursor:pointer}
label.over{background:#8883}
input{display:block;margin:1rem auto 0;max-width:100%;font:inherit}
li{overflow-wrap:anywhere}
</style>
<h1>Books on your Q2</h1>
<label id="drop">Choose books, or drop them here
<input id="pick" type="file" multiple accept=".epub,.mobi,.prc,.txt,.md,.html,.htm"></label>
<p>EPUB, MOBI, TXT, Markdown and HTML. Keep &ldquo;Receive books&rdquo; open on the Q2.</p>
<ul id="log" aria-live="polite"></ul>
<p><a href="/reading-list.csv">Reading list (CSV, for Koona Books)</a></p>
<script>
const why={400:'the name or folder is not accepted',413:'too large',415:'not a book Books can open',507:'the card is full'};
let queue=Promise.resolve();
function send(file){
  const row=document.createElement('li');row.textContent=file.name+': waiting';
  document.getElementById('log').append(row);
  queue=queue.then(()=>new Promise(done=>{
    const form=new FormData();form.append('path','/mnt/mmc/@FOLDER@');form.append('files[]',file);
    const x=new XMLHttpRequest();
    x.upload.onprogress=e=>{if(e.lengthComputable)row.textContent=file.name+': '+Math.floor(e.loaded*100/e.total)+'%'};
    x.onload=()=>{row.textContent=file.name+': '+(x.status===200?'on the Q2':why[x.status]||'refused');done()};
    x.onerror=()=>{row.textContent=file.name+': the Q2 did not answer';done()};
    x.open('POST','/upload');x.send(form);
  }));
}
const drop=document.getElementById('drop'),pick=document.getElementById('pick');
pick.onchange=()=>{[...pick.files].forEach(send);pick.value=''};
for(const e of ['dragover','dragenter'])drop.addEventListener(e,v=>{v.preventDefault();drop.className='over'});
drop.addEventListener('dragleave',()=>drop.className='');
drop.addEventListener('drop',v=>{v.preventDefault();drop.className='';[...v.dataTransfer.files].forEach(send)});
</script></html>
)HTML";
    text.replace(text.find("@FOLDER@"),8,folder_);
    return text;
  }
};
} // namespace books
