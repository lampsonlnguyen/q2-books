// SPDX-License-Identifier: MIT
#pragma once
// Sign-in for catalog requests. A saved user name goes out as HTTP Basic, as
// before; a server that answers 401 with a Digest challenge (RFC 7616: MD5 or
// SHA-256, with or without -sess, qop auth or none) gets a Digest answer, and
// its later requests start with one, so the password is not sent again.
#include "ConnectedConfig.hpp"
#include "FontPackSha256.hpp"
#include "PortableMd5.hpp"
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <string>
#include <unistd.h>

namespace books {
struct DigestChallenge {
  std::string realm,nonce,opaque,algorithm;
  bool qopAuth=false,sha256=false,session=false;
  unsigned count=0;  // requests answered with this nonce
  bool valid() const {return !nonce.empty();}
};
// The best Digest challenge among WWW-Authenticate values (one a line; one
// value may hold several challenges).
inline DigestChallenge parseDigestChallenge(const std::string& headers) {
  DigestChallenge best;
  const std::string low=lowercaseHttp(headers);
  for(size_t at=low.find("digest ");at!=std::string::npos;at=low.find("digest ",at+1)) {
    if(at && low[at-1]!='\n' && low[at-1]!=' ' && low[at-1]!=',')continue;
    DigestChallenge found;
    bool usable=true,sawQop=false;
    for(size_t i=at+7;i<headers.size() && headers[i]!='\n';) {
      i=headers.find_first_not_of(" \t,",i);
      if(i==std::string::npos || headers[i]=='\n')break;
      size_t end=i;
      while(end<headers.size() && (std::isalnum(static_cast<unsigned char>(headers[end])) ||
                                   headers[end]=='-' || headers[end]=='*'))++end;
      const std::string key=low.substr(i,end-i);
      while(end<headers.size() && (headers[end]==' ' || headers[end]=='\t'))++end;
      if(key.empty() || end>=headers.size() || headers[end]!='=')break;  // the next challenge's name
      i=headers.find_first_not_of(" \t",end+1);
      if(i==std::string::npos)break;
      std::string value;
      if(headers[i]=='"') {
        for(++i;i<headers.size() && headers[i]!='"' && headers[i]!='\n';++i) {
          if(headers[i]=='\\' && i+1<headers.size())value+=headers[i++];
          value+=headers[i];
        }
        ++i;  // values keep their escapes: they are sent back, and hashed, as they came
      } else while(i<headers.size() && headers[i]!=',' && headers[i]!='\n' && headers[i]!=' ')value+=headers[i++];
      if(value.size()>512)usable=false;
      if(key=="realm")found.realm=value;
      else if(key=="nonce")found.nonce=value;
      else if(key=="opaque")found.opaque=value;
      else if(key=="algorithm")found.algorithm=value;
      else if(key=="qop") {
        sawQop=true;
        const std::string list=","+lowercaseHttp(value)+",";
        for(size_t k=0;k<list.size();++k) {
          const size_t word=list.find_first_not_of(" ,",k);
          if(word==std::string::npos)break;
          const size_t stop=list.find_first_of(" ,",word);
          if(list.substr(word,stop-word)=="auth")found.qopAuth=true;
          k=stop;
        }
      }
    }
    const std::string algorithm=lowercaseHttp(found.algorithm);
    found.sha256=algorithm.compare(0,7,"sha-256")==0;
    found.session=algorithm.size()>5 && algorithm.compare(algorithm.size()-5,5,"-sess")==0;
    if(!(algorithm.empty() || algorithm=="md5" || algorithm=="md5-sess" ||
         algorithm=="sha-256" || algorithm=="sha-256-sess") || (sawQop && !found.qopAuth))usable=false;
    if(usable && found.valid() && (!best.valid() || (found.sha256 && !best.sha256)))best=std::move(found);
  }
  return best;
}
inline std::string digestQuoted(const std::string& text) {
  std::string out="\"";
  for(char c:text) {if(c=='"' || c=='\\')out+='\\';out+=c;}
  return out+"\"";
}
// The Authorization header for |method| on |target| (a path and its query).
inline std::string digestAuthorization(DigestChallenge& challenge,const std::string& user,
                                       const std::string& password,const std::string& method,
                                       const std::string& target,const std::string& cnonce) {
  const auto hash=[&](const std::string& text) {
    if(!challenge.sha256)return md5String(text);
    FontPackSha256 digest;
    digest.update(text.data(),text.size());
    return digest.hexDigest();
  };
  char count[16]{};
  std::snprintf(count,sizeof count,"%08x",++challenge.count);
  std::string secret=hash(user+":"+challenge.realm+":"+password);
  if(challenge.session)secret=hash(secret+":"+challenge.nonce+":"+cnonce);
  const std::string request=hash(method+":"+target);
  const std::string response=challenge.qopAuth?
      hash(secret+":"+challenge.nonce+":"+count+":"+cnonce+":auth:"+request):
      hash(secret+":"+challenge.nonce+":"+request);
  std::string out="Digest username="+digestQuoted(user)+", realm=\""+challenge.realm+"\", nonce=\""+
      challenge.nonce+"\", uri=\""+target+"\", response=\""+response+"\"";
  if(!challenge.algorithm.empty())out+=", algorithm="+challenge.algorithm;
  if(!challenge.opaque.empty())out+=", opaque=\""+challenge.opaque+"\"";
  if(challenge.qopAuth)out+=std::string(", qop=auth, nc=")+count;
  if(challenge.qopAuth || challenge.session)out+=", cnonce=\""+cnonce+"\"";
  return out;
}
inline std::string digestClientNonce() {
  unsigned char bytes[16]{};
  const int fd=::open("/dev/urandom",O_RDONLY|O_CLOEXEC);
  const bool random=fd>=0 && ::read(fd,bytes,sizeof bytes)==static_cast<ssize_t>(sizeof bytes);
  if(fd>=0)::close(fd);
  if(!random)return {};
  constexpr char hex[]="0123456789abcdef";
  std::string out;
  for(unsigned char b:bytes) {out+=hex[b>>4];out+=hex[b&15];}
  return out;
}
// A GET to a catalog server, signed in when |server| has a user name and the
// address is its own (credentials never go to another host).
inline HttpResponse opdsRequest(const OpdsServer& server,const std::string& url,const HttpSink& sink,
                                size_t maxBytes) {
  if(server.username.empty() || !sameHttpOrigin(server.url,url))return httpRequest(url,sink,maxBytes);
  static std::map<std::string,DigestChallenge> known;  // by scheme, host, port and user
  const auto origin=parseHttpUrl(server.url);
  const std::string key=(origin.secure?"https ":"http ")+origin.host+":"+origin.port+" "+server.username;
  const auto digest=[&](const std::string& address) {
    const std::string cnonce=digestClientNonce();
    auto& challenge=known[key];
    if(cnonce.empty())return std::map<std::string,std::string>{};
    return std::map<std::string,std::string>{{"Authorization",
        digestAuthorization(challenge,server.username,server.password,"GET",parseHttpUrl(address).target,cnonce)}};
  };
  std::string address=url;
  auto response=httpRequest(address,sink,maxBytes,"GET",{},
      known.count(key)?digest(address):opdsHeadersFor(server,address));
  // One answer to a challenge; one more when the server moved the request to
  // another of its addresses, which the first answer did not cover.
  for(int attempt=0;attempt<2 && response.status==401 && !httpAborted();++attempt) {
    auto challenge=parseDigestChallenge(response.challenge);
    if(!challenge.valid() || !sameHttpOrigin(server.url,response.url))break;
    if(attempt && response.url==address)break;  // refused: a wrong password
    known[key]=std::move(challenge);
    address=response.url;
    response=httpRequest(address,sink,maxBytes,"GET",{},digest(address));
  }
  if(response.status==401)known.erase(key);
  return response;
}
inline HttpResponse opdsGetText(const OpdsServer& server,const std::string& url,std::string& text,size_t max) {
  text.clear();
  auto result=opdsRequest(server,url,[&](const char* data,size_t size) {
    if(text.size()>max || size>max-text.size())return false;
    text.append(data,size);return true;
  },max);
  if(!result.ok())text.clear();
  return result;
}
} // namespace books
