/**
 * @file src/platform/windows/launch_reveal.h
 * @brief Watches an application: when to reveal it after its launch, and when to hide the desktop as it closes.
 */
#pragma once

#include "launch_reveal_policy.h"

#include <cstdint>
#include <string>

// winsock2.h must come before anything that includes windows.h
// clang-format off
#include <winsock2.h>
#include <windows.h>
// clang-format on

namespace platf::launch_reveal {
  struct target_t {
    // From launch_splash::show().
    std::uint64_t launch {0};
    std::string name;
    std::string playnite_id;
    // Known up front for Steam; Playnite reports it when the game starts.
    std::string install_dir;
    // The program of a non-Steam shortcut. Only compared with running
    // processes, never opened: any program of the user can edit shortcuts.
    std::string shortcut_program;
    // Reveal a window of any size instead of waiting for full screen.
    bool any_window {false};
  };

  /**
   * @brief Start watching a launch. Replaces any launch still being watched.
   */
  void begin(target_t target);

  /**
   * @brief Stop watching because the application ends. Hides the screen if it was still open.
   */
  void end();

  /**
   * @brief Hide the screen if the full-screen window of the running application is gone.
   *
   * Encoders call this for every captured picture, once its pixels can no longer change. Windows hides a
   * window before it draws what was behind, so no picture of the desktop gets through.
   * @return Whether this call hid the screen.
   */
  bool cover_if_closed();
}  // namespace platf::launch_reveal
