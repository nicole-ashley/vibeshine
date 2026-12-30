/**
 * @file src/launch_splash_art.cpp
 * @brief Layouts of the launch splash, drawn without any platform help.
 */
#include "launch_splash_art.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace launch_splash::art {
  namespace {
    // Linear-filtered area sampling works on premultiplied floats, so that see-through
    // edges do not pick up the colour hidden under them.
    struct surface_t {
      int width {0};
      int height {0};
      std::vector<float> bgra;

      surface_t(const int w, const int h):
          width(w),
          height(h),
          bgra(static_cast<std::size_t>(w) * h * 4) {}

      [[nodiscard]] float *at(const int x, const int y) {
        return &bgra[(static_cast<std::size_t>(y) * width + x) * 4];
      }

      [[nodiscard]] const float *at(const int x, const int y) const {
        return &bgra[(static_cast<std::size_t>(y) * width + x) * 4];
      }
    };

    surface_t premultiplied(const image_t &image) {
      surface_t result(image.width, image.height);
      for (std::size_t i = 0; i < image.bgra.size(); i += 4) {
        const float alpha = image.bgra[i + 3] / 255.0f;
        for (int c = 0; c < 3; ++c) {
          result.bgra[i + c] = image.bgra[i + c] * alpha;
        }
        result.bgra[i + 3] = alpha;
      }
      return result;
    }

    struct weight_t {
      int first {0};
      std::vector<float> values;
    };

    // Covers part of the source: `offset` and `extent` are in source pixels.
    std::vector<weight_t> weights(const int source, const double offset, const double extent, const int target) {
      const double scale = extent / target;
      const double support = std::max(1.0, scale);
      std::vector<weight_t> result(target);
      for (int i = 0; i < target; ++i) {
        const double center = offset + (i + 0.5) * scale - 0.5;
        const int first = static_cast<int>(std::ceil(center - support));
        const int last = static_cast<int>(std::floor(center + support));
        auto &weight = result[i];
        weight.first = std::clamp(first, 0, source - 1);
        weight.values.assign(std::clamp(last, 0, source - 1) - weight.first + 1, 0.0f);
        float total = 0;
        for (int s = first; s <= last; ++s) {
          const auto share = static_cast<float>(std::max(0.0, 1.0 - std::abs(s - center) / support));
          weight.values[std::clamp(s, 0, source - 1) - weight.first] += share;
          total += share;
        }
        for (auto &value : weight.values) {
          value /= total;
        }
      }
      return result;
    }

    surface_t resized(const surface_t &source, const double left, const double top, const double width, const double height, const int target_width, const int target_height) {
      const auto columns = weights(source.width, left, width, target_width);
      const auto rows = weights(source.height, top, height, target_height);
      surface_t half(target_width, source.height);
      for (int y = 0; y < source.height; ++y) {
        for (int x = 0; x < target_width; ++x) {
          auto *out = half.at(x, y);
          for (std::size_t k = 0; k < columns[x].values.size(); ++k) {
            const auto *in = source.at(columns[x].first + static_cast<int>(k), y);
            for (int c = 0; c < 4; ++c) {
              out[c] += in[c] * columns[x].values[k];
            }
          }
        }
      }
      surface_t result(target_width, target_height);
      for (int y = 0; y < target_height; ++y) {
        for (std::size_t k = 0; k < rows[y].values.size(); ++k) {
          const auto *in = half.at(0, rows[y].first + static_cast<int>(k));
          auto *out = result.at(0, y);
          for (int i = 0; i < target_width * 4; ++i) {
            out[i] += in[i] * rows[y].values[k];
          }
        }
      }
      return result;
    }

    // The largest centred part of the source with the target's shape.
    surface_t filled(const surface_t &source, const int width, const int height) {
      const double scale = std::min(static_cast<double>(source.width) / width, static_cast<double>(source.height) / height);
      const double w = width * scale;
      const double h = height * scale;
      return resized(source, (source.width - w) / 2, (source.height - h) / 2, w, h, width, height);
    }

    void blur(surface_t &surface, const int radius) {
      // Three box passes are close to a Gaussian.
      for (int pass = 0; pass < 3; ++pass) {
        for (const bool horizontal : {true, false}) {
          const auto source = surface;
          const int length = horizontal ? surface.width : surface.height;
          const int lines = horizontal ? surface.height : surface.width;
          const auto cell = [&](auto &from, const int line, const int i) {
            return horizontal ? from.at(i, line) : from.at(line, i);
          };
          for (int line = 0; line < lines; ++line) {
            std::array<float, 4> sum {};
            for (int i = -radius; i <= radius; ++i) {
              const auto *in = cell(source, line, std::clamp(i, 0, length - 1));
              for (int c = 0; c < 4; ++c) {
                sum[c] += in[c];
              }
            }
            for (int i = 0; i < length; ++i) {
              auto *out = cell(surface, line, i);
              const auto *leaving = cell(source, line, std::clamp(i - radius, 0, length - 1));
              const auto *entering = cell(source, line, std::clamp(i + radius + 1, 0, length - 1));
              for (int c = 0; c < 4; ++c) {
                out[c] = sum[c] / static_cast<float>(2 * radius + 1);
                sum[c] += entering[c] - leaving[c];
              }
            }
          }
        }
      }
    }

    void fill(image_t &picture, const color_t color) {
      for (std::size_t i = 0; i < picture.bgra.size(); i += 4) {
        picture.bgra[i] = color.b;
        picture.bgra[i + 1] = color.g;
        picture.bgra[i + 2] = color.r;
        picture.bgra[i + 3] = 255;
      }
    }

    // A tiny ordered pattern hides the bands that dark gradients get in 8-bit video.
    float dither(const int x, const int y) {
      constexpr std::array<std::uint8_t, 16> bayer {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
      return (static_cast<float>(bayer[(y & 3) * 4 + (x & 3)]) + 0.5f) / 16.0f;
    }

    std::uint8_t to_byte(const float value, const int x, const int y) {
      return static_cast<std::uint8_t>(std::clamp(value + dither(x, y), 0.0f, 255.0f));
    }

    void draw(image_t &picture, const surface_t &surface, const int left, const int top, const float brightness = 1.0f) {
      for (int y = std::max(0, -top); y < surface.height && y + top < picture.height; ++y) {
        for (int x = std::max(0, -left); x < surface.width && x + left < picture.width; ++x) {
          const auto *in = surface.at(x, y);
          auto *out = &picture.bgra[(static_cast<std::size_t>(y + top) * picture.width + x + left) * 4];
          for (int c = 0; c < 3; ++c) {
            out[c] = to_byte(in[c] * brightness + out[c] * (1.0f - in[3]), x, y);
          }
        }
      }
    }

    // Keeps white text readable on any artwork.
    void shade_bottom(image_t &picture, const double from, const float strength) {
      const int start = static_cast<int>(picture.height * from);
      for (int y = start; y < picture.height; ++y) {
        const float t = static_cast<float>(y - start) / static_cast<float>(picture.height - start);
        const float keep = 1.0f - strength * t * t * (3.0f - 2.0f * t);
        for (int x = 0; x < picture.width; ++x) {
          auto *out = &picture.bgra[(static_cast<std::size_t>(y) * picture.width + x) * 4];
          for (int c = 0; c < 3; ++c) {
            out[c] = to_byte(out[c] * keep, x, y);
          }
        }
      }
    }

    void glow(image_t &picture, const color_t color, const double center_y, const double radius, const float strength) {
      const double cx = picture.width / 2.0;
      const double cy = picture.height * center_y;
      const double r = picture.height * radius;
      const std::array<float, 3> bgr {static_cast<float>(color.b), static_cast<float>(color.g), static_cast<float>(color.r)};
      for (int y = 0; y < picture.height; ++y) {
        for (int x = 0; x < picture.width; ++x) {
          const double distance = std::hypot(x + 0.5 - cx, y + 0.5 - cy) / r;
          if (distance >= 1) {
            continue;
          }
          const auto fade = static_cast<float>((1 - distance) * (1 - distance));
          auto *out = &picture.bgra[(static_cast<std::size_t>(y) * picture.width + x) * 4];
          for (int c = 0; c < 3; ++c) {
            out[c] = to_byte(out[c] + bgr[c] * fade * strength, x, y);
          }
        }
      }
    }

    double luminance(const color_t color) {
      const auto linear = [](const std::uint8_t value) {
        const double v = value / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
      };
      return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b);
    }

    color_t from_hsv(const double hue, const double saturation, const double value) {
      const auto channel = [&](const double n) {
        const double k = std::fmod(n + hue / 60.0, 6.0);
        return static_cast<std::uint8_t>(std::lround(255.0 * (value - value * saturation * std::max(0.0, std::min({k, 4.0 - k, 1.0})))));
      };
      return {channel(5), channel(3), channel(1)};
    }
  }  // namespace

  std::optional<color_t> parse_color(std::string_view text) {
    if (text.starts_with('#')) {
      text.remove_prefix(1);
    }
    std::uint32_t value = 0;
    const auto *end = text.data() + text.size();
    if (text.size() != 6 || std::from_chars(text.data(), end, value, 16).ptr != end) {
      return std::nullopt;
    }
    return color_t {static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
  }

  bool is_placeholder(std::string_view image_path) {
    constexpr std::array<std::string_view, 9> shipped {
      "box.png",
      "desktop-alt.png",
      "desktop.png",
      "input_only.png",
      "playnite_boxart.png",
      "steam.png",
      "template.png",
      "terminate.png",
      "virtual_desktop.png",
    };
    if (image_path.starts_with("./assets/")) {
      image_path.remove_prefix(9);
    }
    return image_path.empty() || std::ranges::find(shipped, image_path) != shipped.end();
  }

  kind_e classify(const image_t &image) {
    if (image.empty()) {
      return kind_e::none;
    }
    const auto alpha = [&](const int x, const int y) {
      return image.bgra[(static_cast<std::size_t>(y) * image.width + x) * 4 + 3];
    };
    const int right = image.width - 1;
    const int bottom = image.height - 1;
    const bool see_through = alpha(0, 0) < 128 && alpha(right, 0) < 128 && alpha(0, bottom) < 128 && alpha(right, bottom) < 128;
    const double shape = static_cast<double>(image.width) / image.height;
    const bool square = shape > 0.9 && shape < 1.1;
    if (see_through || (square && image.width <= 256) || std::max(image.width, image.height) <= 128) {
      return kind_e::icon;
    }
    return shape >= 1.4 && image.width >= 900 ? kind_e::background : kind_e::cover;
  }

  std::optional<color_t> dark_hue(const image_t &icon) {
    if (icon.empty()) {
      return std::nullopt;
    }
    constexpr int buckets = 24;
    std::array<double, buckets> weight {};
    double total = 0;
    const auto step = static_cast<std::size_t>(std::max(1, icon.width * icon.height / 65536)) * 4;
    for (std::size_t i = 0; i + 3 < icon.bgra.size(); i += step) {
      const double b = icon.bgra[i] / 255.0;
      const double g = icon.bgra[i + 1] / 255.0;
      const double r = icon.bgra[i + 2] / 255.0;
      const double alpha = icon.bgra[i + 3] / 255.0;
      const double high = std::max({r, g, b});
      const double range = high - std::min({r, g, b});
      total += alpha;
      if (high < 0.15 || range / high < 0.25) {
        continue;
      }
      double hue = high == r ? std::fmod((g - b) / range + 6.0, 6.0) : high == g ? (b - r) / range + 2.0 :
                                                                                   (r - g) / range + 4.0;
      hue /= 6.0;
      weight[static_cast<std::size_t>(hue * buckets) % buckets] += alpha * range;
    }
    double best = 0;
    double best_weight = 0;
    for (int i = 0; i < buckets; ++i) {
      const double nearby = weight[i] + 0.5 * (weight[(i + 1) % buckets] + weight[(i + buckets - 1) % buckets]);
      if (nearby > best_weight) {
        best_weight = nearby;
        best = (i + 0.5) * 360.0 / buckets;
      }
    }
    if (total <= 0 || best_weight / total < 0.04) {
      return std::nullopt;
    }
    return from_hsv(best, 0.55, 0.16);
  }

  canvas_t compose(const source_t &source, const image_t &image, const int width, const int height) {
    canvas_t canvas;
    canvas.picture = {width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    fill(canvas.picture, source.color);

    const auto kind = source.chosen_by_user && !image.empty() ? kind_e::background : classify(image);
    if (kind == kind_e::none) {
      canvas.name_y = 0.46;
      canvas.name_height = 0.075;
      canvas.spinner_y = 0.60;
      canvas.dark_text = luminance(source.color) > 0.30;
      return canvas;
    }

    const auto artwork = premultiplied(image);
    if (kind == kind_e::background) {
      draw(canvas.picture, filled(artwork, width, height), 0, 0);
      shade_bottom(canvas.picture, 0.52, source.chosen_by_user ? 0.65f : 0.80f);
      if (!source.chosen_by_user) {
        canvas.name_y = 0.72;
      }
      return canvas;
    }

    if (kind == kind_e::cover) {
      // Blur a small copy: the result has no detail to lose.
      constexpr int small = 160;
      auto backdrop = filled(artwork, small, std::max(1, small * height / width));
      blur(backdrop, 7);
      draw(canvas.picture, filled(backdrop, width, height), 0, 0, 0.38f);
      const double scale = std::min(height * 0.60 / image.height, width * 0.60 / image.width);
      const int w = std::max(1, static_cast<int>(std::lround(image.width * scale)));
      const int h = std::max(1, static_cast<int>(std::lround(image.height * scale)));
      draw(canvas.picture, resized(artwork, 0, 0, image.width, image.height, w, h), (width - w) / 2, static_cast<int>(height * 0.40) - h / 2);
      canvas.spinner_y = 0.785;
      return canvas;
    }

    const auto hue = dark_hue(image);
    if (hue) {
      fill(canvas.picture, *hue);
      glow(canvas.picture, {static_cast<std::uint8_t>(std::min(255, hue->r * 4)), static_cast<std::uint8_t>(std::min(255, hue->g * 4)), static_cast<std::uint8_t>(std::min(255, hue->b * 4))}, 0.38, 0.42, 0.45f);
    } else {
      glow(canvas.picture, {255, 255, 255}, 0.38, 0.42, 0.12f);
      canvas.dark_text = luminance(source.color) > 0.30;
    }
    // Small icons would look coarse at full size.
    const double scale = std::min(height * 0.20 / std::max(image.width, image.height), 2.0);
    const int w = std::max(1, static_cast<int>(std::lround(image.width * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(image.height * scale)));
    draw(canvas.picture, resized(artwork, 0, 0, image.width, image.height, w, h), (width - w) / 2, static_cast<int>(height * 0.38) - h / 2);
    canvas.name_y = 0.60;
    canvas.name_height = 0.06;
    canvas.spinner_y = 0.73;
    return canvas;
  }
}  // namespace launch_splash::art
