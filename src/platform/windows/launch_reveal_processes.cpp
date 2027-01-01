/**
 * @file src/platform/windows/launch_reveal_processes.cpp
 * @brief Tells which processes belong to the launched application.
 */
#include "launch_reveal_processes.h"

#include "foreground_app.h"
#include "playnite_integration.h"
#include "src/logging.h"
#include "tools/playnite_launcher/focus_utils.h"
#include "user_files.h"
#include "utf_utils.h"

#include <algorithm>
#include <appmodel.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <psapi.h>
#include <tuple>
#include <utility>
#include <winrt/base.h>

namespace platf::launch_reveal {
  namespace {
    // PACKAGE_FULL_NAME_MAX_LENGTH plus the terminator; MinGW does not define it.
    constexpr std::size_t package_name_length = 128;

    // Set by the thread that launches the application and read by the watcher.
    std::mutex g_launched_mutex;
    DWORD g_launched_pid {0};
    winrt::handle g_launched_job;

    bool is_launched_program(const DWORD pid, HANDLE process) {
      std::lock_guard lock(g_launched_mutex);
      BOOL in_job = FALSE;
      return (pid != 0 && pid == g_launched_pid) || (process && g_launched_job && IsProcessInJob(process, g_launched_job.get(), &in_job) && in_job);
    }

    // Follows the links between WindowsApps and the folder a Store game is really in.
    std::string resolved_path(const std::string &path) {
      winrt::file_handle handle {CreateFileW(utf_utils::from_utf8(path).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
      std::array<wchar_t, 1024> buffer {};
      if (!handle || GetFinalPathNameByHandleW(handle.get(), buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED) - 1 >= buffer.size() - 1) {
        return {};
      }
      const auto result = utf_utils::to_utf8(buffer.data());
      return result.starts_with("\\\\?\\") ? result.substr(4) : result;
    }

    std::string read_package_name(const std::filesystem::path &install_dir) {
      for (const auto *name : {L"AppxManifest.xml", L"MicrosoftGame.config"}) {
        std::ifstream file(install_dir / name, std::ios::binary);
        std::string text(64 * 1024, '\0');
        file.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
        if (auto identity = policy::manifest_identity_name(text); !identity.empty()) {
          return identity;
        }
      }
      return {};
    }

    std::optional<policy::usage_t> read_process_usage(const DWORD pid) {
      const winrt::handle process {OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
      FILETIME created {};
      FILETIME ended {};
      FILETIME kernel {};
      FILETIME user {};
      IO_COUNTERS io {};
      if (!process || !GetProcessTimes(process.get(), &created, &ended, &kernel, &user) || !GetProcessIoCounters(process.get(), &io)) {
        return std::nullopt;
      }
      const auto ticks = [](const FILETIME &time) {
        return (static_cast<std::int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
      };
      // In steps of 100 ns. Downloads count as "other" transfers.
      return policy::usage_t {std::chrono::nanoseconds((ticks(kernel) + ticks(user)) * 100), io.ReadTransferCount + io.WriteTransferCount + io.OtherTransferCount};
    }

    std::vector<DWORD> process_ids() {
      std::vector<DWORD> ids(4096);
      DWORD bytes = 0;
      if (!EnumProcesses(ids.data(), static_cast<DWORD>(ids.size() * sizeof(DWORD)), &bytes)) {
        return {};
      }
      ids.resize(bytes / sizeof(DWORD));
      std::erase(ids, 0);
      return ids;
    }
  }  // namespace

  void set_launched_program(const DWORD pid, HANDLE job) {
    winrt::handle own;
    if (job && !DuplicateHandle(GetCurrentProcess(), job, GetCurrentProcess(), own.put(), JOB_OBJECT_QUERY, FALSE, 0)) {
      BOOST_LOG(warning) << "Launch reveal: could not open the job of the launched program: " << GetLastError();
    }
    std::lock_guard lock(g_launched_mutex);
    g_launched_pid = pid;
    g_launched_job = std::move(own);
  }

  void forget_launched_program() {
    set_launched_program(0, nullptr);
  }

  std::string file_name(const std::string &path) {
    const auto slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
  }

  bool is_part_of_windows(const std::string &exe) {
    std::array<wchar_t, MAX_PATH> windows {};
    const auto length = GetSystemWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    return length > 0 && length < windows.size() && foreground_app::path_is_under_directory(exe, utf_utils::to_utf8(windows.data()));
  }

  processes_t::processes_t(target_t target):
      target_(std::move(target)) {
    // A shortcut to a store or to Playnite only passes the launch on.
    if (const auto name = file_name(target_.shortcut_program); policy::can_be_application(name, policy::store_name(name, {}))) {
      shortcut_dir_ = target_.shortcut_program.substr(0, target_.shortcut_program.size() - name.size());
    }
  }

  void processes_t::refresh_game() {
    std::string install_dir = target_.install_dir;
    std::string exe;
    if (!target_.playnite_id.empty()) {
      for (const auto &game : platf::playnite::get_active_game_statuses()) {
        if (game.active && _stricmp(game.id.c_str(), target_.playnite_id.c_str()) == 0) {
          install_dir = game.install_dir;
          exe = game.exe;
        }
      }
      if (install_dir.empty()) {
        platf::playnite::get_cached_install_dir(target_.playnite_id, install_dir);
      }
    }
    if (install_dir == install_dir_ && exe == exe_) {
      return;
    }
    install_dir_ = install_dir;
    exe_ = exe;
    processes_.clear();
    const std::filesystem::path path(utf_utils::from_utf8(install_dir));
    // A bare drive would match every program on it.
    usable_dir_ = path.has_relative_path() ? install_dir : std::string {};
    resolved_dir_.clear();
    package_name_.clear();
    if (!usable_dir_.empty()) {
      std::tie(resolved_dir_, package_name_) = user_files::read(install_dir, [&] {
        return std::pair(resolved_path(install_dir), read_package_name(path));
      });
    }
    if (package_name_.empty() && path.parent_path().filename() == L"WindowsApps") {
      // These folders are called Name_Version_Architecture_Resource_Publisher.
      const auto folder = utf_utils::to_utf8(path.filename().wstring());
      package_name_ = folder.substr(0, folder.find('_'));
    }
  }

  process_t processes_t::identify(const DWORD pid) {
    process_t result;
    std::wstring path;
    playnite_launcher::focus::get_process_image_path(pid, path);
    result.exe = utf_utils::to_utf8(path);
    const winrt::handle process {OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    if (process) {
      std::array<wchar_t, package_name_length> name {};
      auto length = static_cast<UINT32>(name.size());
      if (GetPackageFullName(process.get(), &length, name.data()) == ERROR_SUCCESS) {
        result.package = utf_utils::to_utf8(name.data());
      }
    }

    // Names only: an "exe" can also be a launcher link such as steam:// or shell:.
    const auto expected = file_name(exe_);
    if (foreground_app::path_is_under_directory(result.exe, usable_dir_)) {
      result.matched_by = "install folder";
    } else if (!resolved_dir_.empty() && foreground_app::path_is_under_directory(resolved_exe(result.exe), resolved_dir_)) {
      result.matched_by = "resolved install folder";
    } else if (policy::package_has_name(result.package, package_name_)) {
      result.matched_by = "Store package";
    } else if (expected.size() > 4 && _stricmp(expected.c_str() + expected.size() - 4, ".exe") == 0 && foreground_app::path_equal_or_basename_match(expected, result.exe)) {
      result.matched_by = "program name";
    } else if (target_.playnite_id.empty() && target_.install_dir.empty() && is_launched_program(pid, process.get())) {
      result.matched_by = "launched process";
    } else if (foreground_app::path_is_under_directory(result.exe, shortcut_dir_)) {
      result.matched_by = "folder of the Steam shortcut";
    } else if (!adopted_exe_.empty() && _stricmp(adopted_exe_.c_str(), result.exe.c_str()) == 0) {
      result.matched_by = "new full-screen window";
    }
    return result;
  }

  const std::string &processes_t::resolved_exe(const std::string &exe) {
    auto &resolved = resolved_exes_[exe];
    // Asking about a program on a server would sign in to it with the computer's own account.
    if (resolved.empty() && !exe.starts_with("\\\\")) {
      resolved = resolved_path(exe);
    }
    return resolved;
  }

  void processes_t::adopt_program(const std::string &exe) {
    adopted_exe_ = exe;
    processes_.clear();
  }

  void processes_t::adopt_frame(HWND frame) {
    adopted_frame_ = frame;
    processes_.clear();
  }

  const process_t &processes_t::process(const DWORD pid) {
    auto &[time, value] = processes_[pid];
    if (time == policy::clock::time_point {} || policy::clock::now() - time > kept_) {
      value = identify(pid);
      time = policy::clock::now();
    }
    return value;
  }

  DWORD processes_t::any_application_process() {
    for (const auto pid : process_ids()) {
      if (!process(pid).matched_by.empty()) {
        return pid;
      }
    }
    return 0;
  }

  std::map<std::uint32_t, policy::usage_t> processes_t::read_usage() {
    std::map<std::uint32_t, policy::usage_t> result;
    for (const auto pid : process_ids()) {
      if (!process(pid).matched_by.empty()) {
        if (const auto usage = read_process_usage(pid)) {
          result.emplace(pid, *usage);
        }
      }
    }
    return result;
  }
}  // namespace platf::launch_reveal
