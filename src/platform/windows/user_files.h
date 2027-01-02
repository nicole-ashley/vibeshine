/**
 * @file src/platform/windows/user_files.h
 * @brief Reads files whose paths come from the signed-in user.
 */
#pragma once

#include "steam_discovery.h"

#include <string>

namespace platf::user_files {
  /**
   * @brief Whether only administrators can change what is at a path: the host's own data and installed Store applications.
   */
  bool is_protected(const std::string &path);

  /**
   * @brief Run a function that reads a path that another program chose.
   *
   * The host has more rights than the user, and would sign in to a server with the computer's own
   * account. So this thread reads as the user, and not at all when nobody is signed in.
   */
  template<class Read>
  auto read(const std::string &path, Read function) -> decltype(function()) {
    return is_protected(path) ? function() : platf::steam::windows_discovery::read_user_source(function);
  }
}  // namespace platf::user_files
