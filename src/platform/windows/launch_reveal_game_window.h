/**
 * @file src/platform/windows/launch_reveal_game_window.h
 * @brief The window whose closing would leave the desktop on screen. Encoders check it with every picture.
 */
#pragma once

#include "launch_reveal.h"

namespace platf::launch_reveal {
  /**
   * @param owner The process that owns the window, which can differ from the one that draws it.
   * @param launch From launch_splash::show().
   */
  void watch_game_window(HWND window, DWORD owner, HMONITOR display, std::uint64_t launch);

  void forget_game_window();

  /**
   * @brief Hide the screen if the window is still open, because the application is being closed.
   */
  void cover_if_open();

  /**
   * @brief Count the window as closed, because the application has ended.
   */
  void game_process_ended();

  HWND watched_game_window();
  DWORD watched_game_owner();
}  // namespace platf::launch_reveal
