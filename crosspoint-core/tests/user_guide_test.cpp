// SPDX-License-Identifier: MIT
#include "UserGuide.hpp"
#include "TxtPackage.hpp"

#include <cassert>
#include <fstream>
#include <iterator>

static std::string payload;
static std::string remoteEtag;
static int requests=0,downloads=0;
static bool online=true;

static books::HttpResponse fetch(const books::HttpSink& sink,const std::string& etag) {
  ++requests;
  if(!online)return {0,0,"Offline"};
  if(!etag.empty() && etag==remoteEtag)return {304,0,{},remoteEtag};
  ++downloads;
  assert(sink(payload.data(),payload.size()));
  return {200,payload.size(),{},remoteEtag};
}

static books::HttpResponse noLink(const books::HttpSink&,const std::string&) {
  return {0,0,books::userGuideNoLink};
}

static std::string read(const std::string& path) {
  std::ifstream file(path,std::ios::binary);
  return {std::istreambuf_iterator<char>(file),{}};
}

// A stand-in for Q2 Pod's player: its User-Agent with |tail| bytes after it.
static void install(const std::string& path,const char* version,size_t tail) {
  std::ofstream(path,std::ios::binary)<<std::string(70000,'\0')<<"Q2Pod/"<<version
      <<" (https://github.com/DiamondBond/q2-pod)"<<std::string(tail,'\0');
}

int main() {
  const std::string url=std::string("https://github.com")+books::q2PodGuideAssetPath;
  const std::string cdn="https://release-assets.githubusercontent.com/asset?sig=abc";
  assert(books::githubReleaseAssetRedirect(url,cdn)==cdn);
  assert(books::githubReleaseAssetRedirect(url,"https://example.org/asset").empty());
  assert(books::githubReleaseAssetRedirect(
      "https://github.com/DiamondBond/q2-pod/releases/download/guide/other.epub",cdn).empty());

  char dir[]="/tmp/books-guide-test-XXXXXX";
  assert(mkdtemp(dir));
  assert(setenv("BOOKS_STATE_DIR",dir,1)==0);
  // No known firmware (as on a host): every open asks the server.
  const std::string player=std::string(dir)+"/demo";
  assert(setenv("BOOKS_FIRMWARE_PLAYER",player.c_str(),1)==0);
  assert(books::installedQ2PodVersion().empty());
  std::string error;
  online=false;
  assert(books::openUserGuide(error,fetch).empty() && error=="Userguide unavailable");
  assert(books::openUserGuide(error,noLink).empty() && error==books::userGuideNoLink);

  online=true;
  remoteEtag="\"guide-1\"";
  payload=books::buildTxtEpub("Guide.txt","First edition");
  const auto path=books::openUserGuide(error,fetch);
  assert(!path.empty() && books::validUserGuideEpub(path) && read(path)==payload && error.empty());
  struct stat first{},second{};
  assert(stat(path.c_str(),&first)==0);
  assert(books::openUserGuide(error,fetch)==path && error.empty());
  assert(stat(path.c_str(),&second)==0 && first.st_ino==second.st_ino && downloads==1);
  // A v1.3.3 cache has no validator. Bootstrap it once without replacing
  // identical EPUB bytes, then check even a same-size update by its tag.
  assert(unlink((path+".etag").c_str())==0);
  assert(books::openUserGuide(error,fetch)==path && downloads==2 && error.empty());
  assert(stat(path.c_str(),&second)==0 && first.st_ino==second.st_ino);

  remoteEtag="\"guide-2\"";
  payload=books::buildTxtEpub("Guide.txt","Other edition");
  assert(static_cast<off_t>(payload.size())==first.st_size);
  assert(books::openUserGuide(error,fetch)==path && read(path)==payload && error.empty());
  const auto latest=payload;
  remoteEtag="\"bad\"";
  payload="Not an EPUB";
  assert(books::openUserGuide(error,fetch)==path && read(path)==latest && !error.empty());
  online=false;
  assert(books::openUserGuide(error,fetch)==path && read(path)==latest && !error.empty());
  assert(requests==7 && downloads==4);
  assert(books::cachedUserGuideStamp(path).etag=="\"guide-2\"");

  // The version is found wherever it lies, across block edges too, and only
  // as the player's User-Agent.
  for(size_t tail: {size_t(0),size_t(32*1024-9),size_t(32*1024-1),size_t(100000)}) {
    install(player,"2.1.1",tail);
    assert(books::installedQ2PodVersion().rfind("2.1.1-",0)==0);
  }
  std::ofstream(player,std::ios::binary)<<"Q2Pod/ (https Q2Pod/2.1.1";
  assert(books::installedQ2PodVersion().empty());

  // First open on a known firmware asks once and downloads nothing new.
  install(player,"2.1.1",5000);
  remoteEtag="\"guide-2\"";
  payload=latest;
  online=true;
  requests=downloads=0;
  assert(!books::userGuideCurrent(path,books::installedQ2PodVersion()));
  assert(books::openUserGuide(error,fetch)==path && error.empty() && requests==1 && downloads==0);
  // From then on it opens without the network, even if the card's times move.
  assert(books::userGuideCurrent(path,books::installedQ2PodVersion()));
  struct timespec moved[2]{{1000000000,0},{1000000000,0}};
  assert(utimensat(AT_FDCWD,path.c_str(),moved,0)==0);
  online=false;
  assert(books::openUserGuide(error,fetch)==path && error.empty() && requests==1);

  // New firmware while offline: the last download opens, and the check is
  // still due once back online.
  install(player,"2.1.2",5000);
  assert(books::openUserGuide(error,fetch)==path && !error.empty() && read(path)==latest && requests==2);
  assert(books::openUserGuide(error,noLink)==path && read(path)==latest && requests==2);
  online=true;
  remoteEtag="\"guide-3\"";
  payload=books::buildTxtEpub("Guide.txt","Third edition, longer");
  assert(books::openUserGuide(error,fetch)==path && error.empty() && read(path)==payload);
  assert(requests==3 && downloads==1);
  assert(books::openUserGuide(error,fetch)==path && requests==3);
  // Another build of the same version is another firmware.
  install(player,"2.1.2",6000);
  assert(books::openUserGuide(error,fetch)==path && requests==4 && downloads==1);

  // A v2.1.10 stamp (size and mtime) is checked by its etag, not downloaded.
  std::ofstream(path+".etag")<<payload.size()<<" 1766700000\n"<<remoteEtag<<"\n";
  assert(books::openUserGuide(error,fetch)==path && requests==5 && downloads==1);
  // A server without validators still counts as checked.
  remoteEtag.clear();
  install(player,"2.1.3",5000);
  assert(books::openUserGuide(error,fetch)==path && requests==6 && downloads==2);
  assert(books::openUserGuide(error,fetch)==path && requests==6);
  // A damaged guide is fetched again, whatever its stamp says.
  std::ofstream(path,std::ios::binary)<<std::string(payload.size(),'x');
  assert(books::openUserGuide(error,fetch)==path && read(path)==payload && downloads==3);
  assert(unlink(player.c_str())==0);
  assert(unlink((path+".etag").c_str())==0);
  assert(unlink(path.c_str())==0);
  assert(rmdir(dir)==0);
}
