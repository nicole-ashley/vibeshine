/**
 * @file src/launch_splash_software.cpp
 * @brief Draws the launch splash in main memory, for encoders without a graphics card.
 */
#include "launch_splash_software.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace launch_splash::software {
  namespace {
    std::uint8_t mix(const int from, const int to, const int alpha) {
      return static_cast<std::uint8_t>((from * (255 - alpha) + to * alpha + 127) / 255);
    }

    double ring_half_width(const double radius) {
      return std::max(radius * 0.0625, 1.0);
    }
  }  // namespace

  void add_glow(strip_t &strip, const art::canvas_t &canvas, const double size) {
    if (!canvas.glow) {
      return;
    }
    const int width = canvas.picture.width;
    strip.glow = art::text_glow(strip.coverage, width, strip.height, size);

    // The whole ring glows evenly, so that nothing has to turn.
    constexpr double ring_opacity = 0.6;
    const double radius = canvas.picture.height * canvas.spinner_radius;
    const double half_width = ring_half_width(radius);
    const double center_y = canvas.picture.height * canvas.spinner_y - strip.top;
    std::vector<std::uint8_t> ring(strip.coverage.size());
    const double reach = radius + half_width + 1;
    const int left = std::clamp(static_cast<int>(width / 2.0 - reach), 0, width);
    const int right = std::clamp(static_cast<int>(width / 2.0 + reach) + 1, 0, width);
    for (int y = std::clamp(static_cast<int>(center_y - reach), 0, strip.height); y < std::clamp(static_cast<int>(center_y + reach) + 1, 0, strip.height); ++y) {
      for (int x = left; x < right; ++x) {
        const double distance = std::abs(std::hypot(x + 0.5 - width / 2.0, y + 0.5 - center_y) - radius);
        ring[static_cast<std::size_t>(y) * width + x] = static_cast<std::uint8_t>(std::lround(std::clamp(half_width + 0.5 - distance, 0.0, 1.0) * ring_opacity * 255));
      }
    }
    strip.spinner_glow = art::text_glow(ring, width, strip.height, size);
  }

  void blender_t::set(std::shared_ptr<const art::canvas_t> canvas, const strip_t &message) {
    canvas_ = std::move(canvas);
    message_ = message;
    base_ = canvas_->picture.bgra;
    splash_ = base_;
    draw_rows(message_.top, message_.top + message_.height, 0, canvas_->picture.width);
  }

  void blender_t::draw_rows(const int top, const int bottom, const int left, const int right) {
    const auto width = static_cast<std::size_t>(canvas_->picture.width);
    const int text = art::text_value(*canvas_);
    const int spinner = static_cast<int>(std::lround(glow_opacity_ * 256));
    for (int y = top; y < bottom; ++y) {
      for (int x = left; x < right; ++x) {
        const auto at = (y - message_.top) * width + x;
        const auto pixel = (y * width + x) * 4;
        for (int c = 0; c < 3; ++c) {
          int value = canvas_->picture.bgra[pixel + c];
          if (!message_.glow.empty()) {
            value = mix(value, 0, message_.glow[at]);
          }
          if (!message_.spinner_glow.empty()) {
            value = mix(value, 0, message_.spinner_glow[at] * spinner >> 8);
          }
          base_[pixel + c] = splash_[pixel + c] = mix(value, text, message_.coverage[at]);
        }
      }
    }
  }

  void blender_t::draw_spinner(const frame_t &frame) {
    const int width = canvas_->picture.width;
    const int height = canvas_->picture.height;
    if (glow_opacity_ != frame.spinner_opacity) {
      glow_opacity_ = frame.spinner_opacity;
      // The glow is round, so it is as wide as the strip is high.
      const int reach = std::max(message_.height, 1);
      draw_rows(message_.top, message_.top + message_.height, std::clamp(width / 2 - reach, 0, width), std::clamp(width / 2 + reach, 0, width));
    }
    const double radius = height * canvas_->spinner_radius;
    const double half_width = ring_half_width(radius);
    const double center_x = width / 2.0;
    const double center_y = height * canvas_->spinner_y;
    const double reach = radius + half_width + 1;
    const int left = std::clamp(static_cast<int>(center_x - reach), 0, width);
    const int right = std::clamp(static_cast<int>(center_x + reach) + 1, 0, width);
    const int top = std::clamp(static_cast<int>(center_y - reach), 0, height);
    const int bottom = std::clamp(static_cast<int>(center_y + reach) + 1, 0, height);
    const int text = art::text_value(*canvas_);
    for (int y = top; y < bottom; ++y) {
      const auto row = static_cast<std::size_t>(y) * width * 4;
      for (int x = left; x < right; ++x) {
        const auto pixel = row + static_cast<std::size_t>(x) * 4;
        const double dx = x + 0.5 - center_x;
        const double dy = y + 0.5 - center_y;
        const double ring = std::clamp(half_width + 0.5 - std::abs(std::hypot(dx, dy) - radius), 0.0, 1.0);
        // One bright quarter, with its ends smoothed over a pixel.
        const double turn = std::atan2(dx, -dy) / (2 * std::numbers::pi) - frame.spinner_turn + 0.5;
        const double from_middle = std::abs(turn - std::floor(turn) - 0.5);
        const double bright = std::clamp((0.125 - from_middle) * 2 * std::numbers::pi * radius + 0.5, 0.0, 1.0);
        const double alpha = ring * std::lerp(0.28, 0.9, bright) * frame.spinner_opacity;
        for (int c = 0; c < 3; ++c) {
          splash_[pixel + c] = mix(base_[pixel + c], text, static_cast<int>(std::lround(alpha * 255)));
        }
      }
    }
  }

  std::uint8_t *blender_t::draw(const frame_t &frame, const std::uint8_t *captured, const int row_pitch) {
    draw_spinner(frame);
    if (frame.opacity >= 1 && frame.brightness >= 1) {
      return splash_.data();
    }
    output_.resize(splash_.size());
    const auto splash_share = static_cast<unsigned>(std::lround(std::clamp(frame.opacity * frame.brightness, 0.0f, 1.0f) * 256));
    const auto captured_share = captured ? static_cast<unsigned>(std::lround(std::clamp(1 - frame.opacity, 0.0f, 1.0f) * 256)) : 0u;
    const auto row_size = static_cast<std::size_t>(canvas_->picture.width) * 4;
    for (int y = 0; y < canvas_->picture.height; ++y) {
      const auto *splash = &splash_[y * row_size];
      auto *out = &output_[y * row_size];
      if (captured_share == 0) {
        for (std::size_t i = 0; i < row_size; ++i) {
          out[i] = static_cast<std::uint8_t>(splash[i] * splash_share >> 8);
        }
        continue;
      }
      const auto *behind = captured + static_cast<std::ptrdiff_t>(y) * row_pitch;
      for (std::size_t i = 0; i < row_size; ++i) {
        out[i] = static_cast<std::uint8_t>(std::min((splash[i] * splash_share + behind[i] * captured_share) >> 8, 255u));
      }
    }
    return output_.data();
  }
}  // namespace launch_splash::software
