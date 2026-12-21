// SPDX-License-Identifier: MIT
#pragma once
// The Books card app's folder, for when BOOKS_STATE_DIR isn't set (the
// launcher sets it). Q2 Pod 2.x can keep a relocatable app in
// /mnt/mmc/.q2/apps/books/ instead of /mnt/mmc/.books/ and passes the folder
// in Q2_APP_DIR; older firmware sets nothing, so the root's folder follows.
// https://github.com/DiamondBond/q2-pod/blob/main/docs/apps.md#app-directory
#include <cstdlib>
#include <string>
#include <sys/stat.h>

namespace books {

inline const char* appDir() {
  static const std::string dir = [] {
    const char* env = std::getenv("Q2_APP_DIR");
    struct stat st {};
    if (env && *env && ::stat((std::string(env) + "/q2-books").c_str(), &st) == 0 && S_ISREG(st.st_mode))
      return std::string(env);
    return std::string("/mnt/mmc/.books");
  }();
  return dir.c_str();
}

}  // namespace books
