// SPDX-License-Identifier: MIT
#pragma once
// The shelf as a CSV file in the columns Koona Books' "Book list as CSV"
// add-on writes and reads: Koona marks its own copies read from it, and any
// spreadsheet opens it. It is made from the shelf's indexes; a book the shelf
// has not indexed yet is, for up to five seconds, and then goes by its file name.
#include "ShelfBookInfo.hpp"
#include "ShelfCollections.hpp"
#include "ShelfDetails.hpp"
#include "ShelfHistory.hpp"
#include "ShelfIndexer.hpp"
#include "ShelfLibrary.hpp"
#include "ShelfProgress.hpp"
#include "ShelfReadingStatus.hpp"
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace books {
inline constexpr char readingListName[]="Reading list.csv";

// One cell: a line break is a space, one a spreadsheet would run as a formula
// gets an apostrophe in front, one that holds a separator is quoted.
inline std::string csvCell(std::string text) {
  for(char& c:text)if(static_cast<unsigned char>(c)<0x20)c=' ';
  if(!text.empty() && (text[0]=='=' || text[0]=='+' || text[0]=='-' || text[0]=='@'))text.insert(0,1,'\'');
  if(text.find_first_of(",;|\"")==std::string::npos)return text;
  std::string out="\"";
  for(char c:text) {if(c=='"')out+='"';out+=c;}
  return out+"\"";
}
// An EPUB's authors are kept as "Terry Pratchett, Neil Gaiman"; the list needs
// "; " between them. "Tolkien, J. R. R." is one author and stays as it is.
inline std::string csvAuthors(const std::string& authors) {
  if(authors.find(';')!=std::string::npos)return authors;
  std::vector<std::string> names;
  for(size_t at=0;;) {
    const size_t end=authors.find(", ",at);
    names.push_back(authors.substr(at,end==std::string::npos?end:end-at));
    if(end==std::string::npos)break;
    at=end+2;
  }
  for(const auto& name:names)if(name.find(' ')==std::string::npos)return authors;
  if(names.size()==2 && names[1].back()=='.')return authors;
  std::string out;
  for(const auto& name:names)out+=(out.empty()?"":"; ")+name;
  return out;
}
inline std::string readingListCsv(const std::string& booksRoot) {
  std::string out="Title,Authors,Series,Series index,Language,Publisher,Published,ISBN,Tags,Status,"
                  "Progress,Finished,Added,Favorite\r\n";
  const auto recent=loadRecentBooks();
  const auto collections=loadCollections();
  const auto patience=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  for(const auto& book:scanCardBooks(booksRoot)) {
    ShelfBookInfo info;
    bool known=loadShelfBookInfo(book.path,info);
    if(!known && std::chrono::steady_clock::now()<patience) {
      (void)indexShelfBook(book.path,&info,false);
      known=!info.title.empty();
    }
    if(!known) {
      ShelfDetails details;
      if(loadShelfDetails(book.path,details)) {info.title=details.title;info.author=details.author;}
    }
    if(info.title.empty())info.title=book.label;
    std::string tags,volume,progress;
    for(const auto& group:collections.groups)
      if(group.second.count(book.path))tags+=(tags.empty()?"":"; ")+group.first;
    if(info.volume) {
      char number[32]{};
      std::snprintf(number,sizeof number,"%g",static_cast<double>(*info.volume));
      volume=number;
    }
    const auto status=shelfReadingStatus(book.path,recent);
    uint32_t ppm=0;
    // A finished or unread mark made by hand wins over the last page opened.
    if(status==ReadingStatus::Completed)progress="100%";
    else if(status==ReadingStatus::Reading && loadShelfProgress(book.path,ppm))
      progress=std::to_string(std::min(ppm,1000000u)/10000u)+"%";
    const std::time_t added=book.modified;
    std::tm day{};
    char date[16]{};
    if(added>0 && localtime_r(&added,&day))std::strftime(date,sizeof date,"%Y-%m-%d",&day);
    // Published and Finished stay empty: Books does not keep those days.
    const std::string cells[]={info.title,csvAuthors(info.author),info.series,volume,
        info.language=="und"?std::string():info.language,info.publisher,"",info.isbn,tags,
        status==ReadingStatus::Completed?"Finished":status==ReadingStatus::Reading?"Reading":"Unread",
        progress,"",date,collections.favorites.count(book.path)?"Yes":""};
    bool first=true;
    for(const auto& cell:cells) {if(!first)out+=',';out+=csvCell(cell);first=false;}
    out+="\r\n";
  }
  return out;
}
// Writes Books/Reading list.csv, where a cable or Koona's card view finds it.
inline bool saveReadingList(const std::string& booksRoot) {
  return writeStatusFile(booksRoot+"/"+readingListName,readingListCsv(booksRoot));
}
} // namespace books
