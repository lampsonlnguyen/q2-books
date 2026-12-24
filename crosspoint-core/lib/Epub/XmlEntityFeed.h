#pragma once
// Feeds a book's OPF, NCX or navigation document to expat through the same
// entity repair chapters get. A title such as "Tom & Jerry" with its ampersand
// left bare is not well-formed: it failed the whole package, so the book
// would not open, or lost its table of contents.

#include <expat.h>

#include <cstddef>
#include <cstdint>

#include "Epub/XmlEntityRepair.h"

class XmlEntityFeed {
 public:
  static constexpr size_t kSlice = 1024;  // largest input per call

  XML_Status parse(XML_Parser parser, const uint8_t* data, size_t len, bool last) {
    const size_t n = repair_.process(reinterpret_cast<const char*>(data), len, last, out_);
    return XML_Parse(parser, out_, static_cast<int>(n), last);
  }

 private:
  XmlEntityRepair repair_;
  char out_[XmlEntityRepair::maxOutput(kSlice)];
};
