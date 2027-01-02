/**
 * @file src/platform/windows/launch_splash_software.h
 * @brief Shows the launch splash in streams that are captured to main memory.
 */
#pragma once

#include "launch_reveal_frames.h"
#include "src/launch_splash_software.h"
#include "src/platform/common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace platf::launch_splash_software {
  /**
   * @brief One per encoder. Not thread safe.
   */
  class drawer_t {
  public:
    struct picture_t {
      std::uint8_t *data {nullptr};  // BGRA.
      int row_pitch {0};
    };

    explicit drawer_t(const display_t *display);

    /**
     * @brief Draw over a captured picture if there is something to draw.
     * @return What to encode: valid until the next call, or as long as the image.
     */
    picture_t apply(const img_t &img);

    /**
     * @brief Draw again without a new captured picture. Empty when there never was one.
     */
    picture_t redraw();

    [[nodiscard]] bool animating() const;

  private:
    picture_t draw(const ::launch_splash::frame_t &frame);
    void publish();

    RECT display_rect_ {};
    launch_reveal::picture_tap_t tap_;
    launch_reveal::policy::clock::time_point captured_at_ {};
    bool published_ {true};

    int width_ {0};
    int height_ {0};
    std::vector<std::uint8_t> captured_;
    ::launch_splash::software::blender_t blender_;
    std::uint64_t launch_ {0};
    std::string message_;
    bool visible_ {false};
  };
}  // namespace platf::launch_splash_software
