/**
 * @file src/platform/windows/launch_splash_software.cpp
 * @brief Shows the launch splash in streams that are captured to main memory.
 */
#include "launch_splash_software.h"

#include "launch_reveal.h"
#include "launch_splash_renderer.h"

#include <algorithm>

namespace platf::launch_splash_software {
  drawer_t::drawer_t(const display_t *display) {
    if (display) {
      display_rect_ = {display->offset_x, display->offset_y, display->offset_x + display->width, display->offset_y + display->height};
    }
  }

  bool drawer_t::animating() const {
    return visible_ || ::launch_splash::current();
  }

  drawer_t::picture_t drawer_t::apply(const img_t &img) {
    const picture_t picture {img.data, img.row_pitch};
    if (!img.data || img.pixel_pitch != 4 || img.width <= 0 || img.height <= 0) {
      return picture;
    }
    launch_reveal::cover_if_closed();
    const auto frame = ::launch_splash::current();
    if (!frame) {
      if (visible_) {
        visible_ = false;
        blender_ = {};
        launch_ = 0;
      }
      captured_ = {};
      return picture;
    }

    // Kept for frames that have to be drawn without a new picture.
    const auto row = static_cast<std::size_t>(img.width) * 4;
    if (width_ != img.width || height_ != img.height) {
      launch_ = 0;
      width_ = img.width;
      height_ = img.height;
    }
    captured_.resize(row * height_);
    for (int y = 0; y < height_; ++y) {
      std::copy_n(img.data + static_cast<std::ptrdiff_t>(y) * img.row_pitch, row, &captured_[y * row]);
    }
    captured_at_ = launch_reveal::policy::clock::now();
    // Before the first capture there is only a black placeholder, which has no time.
    published_ = !img.host_processing_timestamp;
    publish();
    return draw(*frame);
  }

  drawer_t::picture_t drawer_t::redraw() {
    if (captured_.empty()) {
      visible_ = false;
      return {};
    }
    publish();
    if (const auto frame = ::launch_splash::current()) {
      return draw(*frame);
    }
    visible_ = false;
    return {captured_.data(), width_ * 4};
  }

  void drawer_t::publish() {
    if (!published_) {
      published_ = tap_.publish(captured_.data(), width_, height_, captured_at_, display_rect_);
    }
  }

  drawer_t::picture_t drawer_t::draw(const ::launch_splash::frame_t &frame) {
    const auto message = frame.message + '\n' + frame.hint;
    if (launch_ != frame.launch || message_ != message) {
      auto canvas = launch_splash_renderer::shared_canvas(frame, width_, height_);
      const auto strip = launch_splash_renderer::draw_message(*canvas, frame);
      blender_.set(std::move(canvas), strip);
      launch_ = frame.launch;
      message_ = message;
    }
    visible_ = true;
    ::launch_splash::mark_drawn();
    return {blender_.draw(frame, captured_.data(), width_ * 4), width_ * 4};
  }
}  // namespace platf::launch_splash_software
