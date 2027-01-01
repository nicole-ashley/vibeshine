/**
 * @file src/platform/windows/launch_reveal_windows.h
 * @brief The windows on the streamed display while an application is watched.
 */
#pragma once

#include "launch_reveal_processes.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace platf::launch_reveal {
  // The window around a Store application. It belongs to ApplicationFrameHost.exe.
  constexpr std::string_view store_frame_class = "ApplicationFrameWindow";

  struct window_t {
    HWND handle {};
    DWORD pid {0};
    policy::area_t area;  // Clipped to the display.
    std::string window_class;
    bool passive {false};
    process_t process;
  };

  std::string window_class(HWND window);

  /**
   * @brief The application that a window belongs to (`Name_Publisher!Application`), or an empty string.
   *
   * Full-screen Store applications are not inside their frame window, but the frame still says whose it is.
   * Needs COM.
   */
  std::string application_id(HWND window);

  /**
   * @brief The process that draws a window. Store apps can live inside a frame window owned by ApplicationFrameHost.exe.
   */
  DWORD content_process(HWND window, const std::string &name);

  /**
   * @brief Whether a window is a message that blocks the window it belongs to.
   */
  bool blocks_its_owner(HWND window);

  /**
   * @brief Whether a window is closable, but neither resizable nor minimisable.
   */
  bool looks_like_message(HWND window);

  /**
   * @brief Whether a window is a dialogue box that the player can answer.
   *
   * Some applications use a dialogue box without a title or buttons for a picture while they load.
   */
  bool is_message_box(const window_t &window);

  /**
   * @brief Whether Windows reports that a program has crashed.
   */
  bool is_crash_report(const window_t &window);

  /**
   * @brief Whether Windows itself reports a problem, such as a missing DLL, a crash or a blocked program.
   */
  bool is_system_error(const window_t &window);

  /**
   * @param display The streamed display, if it is known.
   * @return The windows on the display, front to back.
   */
  std::vector<window_t> enumerate_windows(processes_t &processes, const std::optional<RECT> &display);

  /**
   * @brief Another full-screen window of the same program, if it is on top now.
   *
   * Some games show every intro video in a window of its own, above their main window.
   */
  HWND next_game_window(DWORD pid, HMONITOR display);
}  // namespace platf::launch_reveal
