/**
 * @file src/launch_splash_art.h
 * @brief Layouts of the launch splash, drawn without any platform help.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace launch_splash::art {
  struct color_t {
    std::uint8_t r {0};
    std::uint8_t g {0};
    std::uint8_t b {0};

    bool operator==(const color_t &) const = default;
  };

  /**
   * @brief Straight-alpha BGRA rows without padding.
   */
  struct image_t {
    int width {0};
    int height {0};
    std::vector<std::uint8_t> bgra;

    [[nodiscard]] bool empty() const {
      return width <= 0 || height <= 0 || bgra.size() != static_cast<std::size_t>(width) * height * 4;
    }
  };

  enum class kind_e {
    none,
    background,  // Wide artwork: fills the screen.
    cover,  // Box art: stands on a blurred copy of itself.
    icon,  // Small or see-through: glows on a dark colour taken from it.
  };

  struct source_t {
    std::string image_path;  // Empty for a plain background.
    bool chosen_by_user {false};  // Fills the screen.
    bool hide_name {false};  // For artwork that already includes the name.
    color_t color {24, 26, 31};
    std::vector<std::string> fallbacks {};  // The application's other artwork, best first, for when image_path cannot be read.
  };

  /**
   * @brief A finished picture and where the text and spinner belong. Positions are shares of the size.
   */
  struct canvas_t {
    image_t picture;  // Opaque.
    std::optional<double> name_y;  // Centre of the name, or nothing to leave it out.
    double name_height {0.05};
    double message_y {0.885};
    double spinner_y {0.81};
    double spinner_radius {0.022};
    bool dark_text {false};
    // Artwork behind the text can be bright, so the text needs a glow.
    bool glow {false};
  };

  // Share of the canvas height.
  constexpr double message_size = 0.026;
  // Share of `name_height`.
  constexpr double name_text_size = 0.72;

  /**
   * @brief Red, green and blue of the text on a canvas.
   */
  constexpr int text_value(const canvas_t &canvas) {
    return canvas.dark_text ? 28 : 255;
  }

  // How far the glow reaches, in text sizes.
  constexpr double glow_reach = 6.3;

  /**
   * @brief A soft black glow that keeps white text readable on bright pictures.
   * @param coverage One byte per pixel.
   * @param size The text's size in pixels.
   * @return How much to darken each pixel, 0 to 255.
   */
  std::vector<std::uint8_t> text_glow(const std::vector<std::uint8_t> &coverage, int width, int height, double size);

  /**
   * @brief Draw the name, with its glow, into the picture.
   * @param coverage Whole rows of the picture, one byte per pixel.
   * @param top The first of these rows.
   */
  void draw_name(canvas_t &canvas, const std::vector<std::uint8_t> &coverage, int top, double size);

  std::optional<color_t> parse_color(std::string_view text);

  /**
   * @brief Whether a path is one of the pictures that ship with the host rather than artwork.
   */
  bool is_placeholder(std::string_view image_path);

  kind_e classify(const image_t &image);

  /**
   * @brief The icon's main hue, darkened. Nothing for black, white and grey icons.
   */
  std::optional<color_t> dark_hue(const image_t &icon);

  /**
   * @param image The decoded artwork, or an empty image.
   */
  canvas_t compose(const source_t &source, const image_t &image, int width, int height);
}  // namespace launch_splash::art
