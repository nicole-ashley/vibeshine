/**
 * @file src/platform/windows/user_files.cpp
 * @brief Reads files whose paths come from the signed-in user.
 */
// winsock2.h must come before anything that includes windows.h
// clang-format off
#include <winsock2.h>
#include "user_files.h"
// clang-format on

#include "foreground_app.h"
#include "src/platform/common.h"
#include "utf_utils.h"

#include <cstdlib>
#include <filesystem>

namespace platf::user_files {
  bool is_protected(const std::string &path) {
    std::error_code ec;
    const auto absolute = utf_utils::to_utf8(std::filesystem::absolute(utf_utils::from_utf8(path), ec).wstring());
    if (ec) {
      return false;
    }
    if (foreground_app::path_is_under_directory(absolute, utf_utils::to_utf8(platf::appdata().wstring()))) {
      return true;
    }
    const auto *programs = _wgetenv(L"ProgramW6432");
    return programs && foreground_app::path_is_under_directory(absolute, utf_utils::to_utf8(programs) + "\\WindowsApps");
  }
}  // namespace platf::user_files
