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
#include <d3d11.h>
#include <winrt/base.h>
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

  /**
   * @brief Copies captured frames to the watcher at a low rate while a launch is watched.
   *
   * `copy` must run while the frame's keyed mutex is held and `publish` may run after
   * it is released, both on the thread that owns the device context. Neither
   * touches pipeline state. `publish` must also run regularly while no new frames arrive:
   * the last frame before the screen goes still may have come too soon after another.
   */
  class frame_tap_t {
  public:
    void copy(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *frame);
    /**
     * @param display_rect Where the display is on the desktop, counted from the top left of all displays.
     * @param turns How many quarter turns the display is rotated, 0 to 3.
     */
    void publish(ID3D11DeviceContext *context, const RECT &display_rect, int turns);

  private:
    bool prepare(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &frame);

    winrt::com_ptr<ID3D11Texture2D> mips_;
    winrt::com_ptr<ID3D11ShaderResourceView> mips_view_;
    winrt::com_ptr<ID3D11Texture2D> readback_;
    UINT source_width_ {0};
    UINT source_height_ {0};
    UINT level_ {0};
    DXGI_FORMAT format_ {DXGI_FORMAT_UNKNOWN};
    bool failed_ {false};
    bool copied_ {false};
    policy::clock::time_point copy_time_ {};
    policy::clock::time_point last_publish_ {};
  };

  /**
   * @brief Does the same for pictures in main memory.
   */
  class picture_tap_t {
  public:
    /**
     * @param bgra Rows without padding.
     * @param display_rect Where the display is on the desktop, counted from the top left of all displays.
     * @return False to try again soon: another picture was published too recently.
     */
    bool publish(const std::uint8_t *bgra, int width, int height, policy::clock::time_point time, const RECT &display_rect);

  private:
    policy::clock::time_point last_publish_ {};
  };
}  // namespace platf::launch_reveal
