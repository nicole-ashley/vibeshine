/**
 * @file src/platform/windows/launch_reveal_frames.h
 * @brief Small copies of the captured pictures for the watcher of a launch.
 */
#pragma once

#include "launch_reveal_policy.h"

#include <cstdint>
#include <memory>

// winsock2.h must come before anything that includes windows.h
// clang-format off
#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <winrt/base.h>
// clang-format on

namespace platf::launch_reveal {
  struct frame_t {
    policy::clock::time_point time;
    policy::picture_t cells;
    RECT display {};
  };

  /**
   * @brief Whether the encoders should copy pictures. The copies below do nothing otherwise.
   */
  void watch_frames(bool watching);

  /**
   * @brief The newest copy, or null.
   */
  std::shared_ptr<const frame_t> newest_frame();
  void forget_frame();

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
