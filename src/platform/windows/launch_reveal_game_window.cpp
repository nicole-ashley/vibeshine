/**
 * @file src/platform/windows/launch_reveal_game_window.cpp
 * @brief The window whose closing would leave the desktop on screen. Encoders check it with every picture.
 */
#include "launch_reveal_game_window.h"

#include "launch_reveal_windows.h"
#include "src/launch_splash.h"
#include "src/logging.h"

#include <atomic>

namespace platf::launch_reveal {
  namespace {
    // The full-screen window that the encoders keep an eye on, or null.
    std::atomic<HWND> g_game_window {nullptr};
    std::atomic<DWORD> g_game_pid {0};
    std::atomic<HMONITOR> g_game_monitor {nullptr};
    std::atomic<std::uint64_t> g_game_launch {0};
    // What that costs.
    std::atomic<std::uint64_t> g_checks {0};
    std::atomic<std::int64_t> g_check_nanoseconds {0};
  }  // namespace

  void watch_game_window(HWND window, const DWORD owner, HMONITOR display, const std::uint64_t launch) {
    g_game_window = nullptr;
    g_game_pid = owner;
    g_game_monitor = display;
    g_game_launch = launch;
    g_game_window = window;
  }

  void forget_game_window() {
    g_game_window = nullptr;
  }

  void cover_if_open() {
    if (g_game_window.exchange(nullptr) && ::launch_splash::cover(g_game_launch)) {
      BOOST_LOG(info) << "Launch reveal: hiding the screen: the application is being closed";
    }
  }

  void game_process_ended() {
    g_game_pid = 0;
  }

  HWND watched_game_window() {
    return g_game_window;
  }

  DWORD watched_game_owner() {
    return g_game_pid;
  }

  bool cover_if_closed() {
    auto window = g_game_window.load();
    if (!window) {
      return false;
    }
    const auto start = policy::clock::now();
    DWORD pid = 0;
    // The handle of a closed window can come back for another program.
    const bool open = GetWindowThreadProcessId(window, &pid) != 0 && pid == g_game_pid.load() && IsWindowVisible(window);
    const auto spent = g_check_nanoseconds += std::chrono::nanoseconds(policy::clock::now() - start).count();
    const auto checks = ++g_checks;
    if (open) {
      return false;
    }
    const auto next = next_game_window(g_game_pid, g_game_monitor);
    if (!g_game_window.compare_exchange_strong(window, next)) {
      return false;
    }
    if (next) {
      BOOST_LOG(info) << "Launch reveal: the application's window closed, but another one fills the screen";
      return false;
    }
    const bool covered = ::launch_splash::cover(g_game_launch);
    BOOST_LOG(info) << "Launch reveal: " << (covered ? "hiding the screen: " : "") << "the application's window closed ("
                    << checks << " checks, " << spent / static_cast<std::int64_t>(checks) << " ns each)";
    return covered;
  }
}  // namespace platf::launch_reveal
