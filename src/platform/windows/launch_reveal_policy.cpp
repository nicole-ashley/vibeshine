/**
 * @file src/platform/windows/launch_reveal_policy.cpp
 * @brief Value-only decisions for "has the launched game drawn its first picture yet?".
 */
#include "launch_reveal_policy.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace platf::launch_reveal::policy {
  namespace {
    constexpr int changed_threshold = 16;
    constexpr int detail_threshold = 12;

    struct cells_t {
      int left;
      int top;
      int right;
      int bottom;

      [[nodiscard]] int count() const {
        return std::max(0, right - left) * std::max(0, bottom - top);
      }
    };

    // Whole cells inside the area; a tiny area still gets the cell it touches.
    cells_t cells_in(const picture_t &picture, const area_t &area) {
      const auto low = [](const double value, const int size) {
        return std::clamp(static_cast<int>(std::ceil(value * size - 0.01)), 0, size - 1);
      };
      const auto high = [](const double value, const int size, const int start) {
        return std::clamp(static_cast<int>(std::floor(value * size + 0.01)), start + 1, size);
      };
      const int left = low(area.left, picture.width);
      const int top = low(area.top, picture.height);
      return {left, top, high(area.right, picture.width, left), high(area.bottom, picture.height, top)};
    }

    const std::uint8_t *at(const picture_t &picture, const int x, const int y) {
      return picture.rgb.data() + (static_cast<std::size_t>(y) * picture.width + x) * 3;
    }

    int distance(const std::uint8_t *a, const std::uint8_t *b) {
      return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
    }

    bool equal_ignoring_case(const std::string_view a, const std::string_view b) {
      return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const unsigned char x, const unsigned char y) {
               return std::tolower(x) == std::tolower(y);
             });
    }
  }  // namespace

  area_t intersect(const area_t &a, const area_t &b) {
    return {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
  }

  picture_t shrink(const picture_t &source, const int maximum_width) {
    if (!source.valid() || maximum_width <= 0 || source.width <= maximum_width) {
      return source;
    }
    picture_t result;
    result.width = maximum_width;
    result.height = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(source.height) * maximum_width / source.width)),
      1,
      source.height
    );
    result.rgb.resize(static_cast<std::size_t>(result.width) * result.height * 3);
    for (int y = 0; y < result.height; ++y) {
      const int y0 = y * source.height / result.height;
      const int y1 = (y + 1) * source.height / result.height;
      for (int x = 0; x < result.width; ++x) {
        const int x0 = x * source.width / result.width;
        const int x1 = (x + 1) * source.width / result.width;
        std::array<std::uint64_t, 3> sum {};
        for (int sy = y0; sy < y1; ++sy) {
          for (int sx = x0; sx < x1; ++sx) {
            const auto *pixel = at(source, sx, sy);
            for (int c = 0; c < 3; ++c) {
              sum[c] += pixel[c];
            }
          }
        }
        const auto count = static_cast<std::uint64_t>(y1 - y0) * (x1 - x0);
        for (int c = 0; c < 3; ++c) {
          result.rgb[(static_cast<std::size_t>(y) * result.width + x) * 3 + c] = static_cast<std::uint8_t>(sum[c] / count);
        }
      }
    }
    return result;
  }

  std::optional<double> changed_share(const picture_t &before, const picture_t &after, const area_t &area) {
    if (!before.valid() || !after.valid() || before.width != after.width || before.height != after.height || area.size() <= 0) {
      return std::nullopt;
    }
    const auto cells = cells_in(after, area);
    int changed = 0;
    for (int y = cells.top; y < cells.bottom; ++y) {
      for (int x = cells.left; x < cells.right; ++x) {
        changed += distance(at(before, x, y), at(after, x, y)) > changed_threshold;
      }
    }
    return static_cast<double>(changed) / cells.count();
  }

  double detail_share(const picture_t &picture, const area_t &area) {
    if (!picture.valid() || area.size() <= 0) {
      return 0;
    }
    const double side = (area.right - area.left) * ignored_side;
    const double end = (area.bottom - area.top) * ignored_top_and_bottom;
    const auto cells = cells_in(picture, {area.left + side, area.top + end, area.right - side, area.bottom - end});
    std::array<std::vector<std::uint8_t>, 3> channels;
    for (int y = cells.top; y < cells.bottom; ++y) {
      for (int x = cells.left; x < cells.right; ++x) {
        for (int c = 0; c < 3; ++c) {
          channels[c].push_back(at(picture, x, y)[c]);
        }
      }
    }
    std::array<std::uint8_t, 3> median {};
    for (int c = 0; c < 3; ++c) {
      const auto middle = channels[c].begin() + static_cast<std::ptrdiff_t>(channels[c].size() / 2);
      std::nth_element(channels[c].begin(), middle, channels[c].end());
      median[c] = *middle;
    }
    int detailed = 0;
    for (int y = cells.top; y < cells.bottom; ++y) {
      for (int x = cells.left; x < cells.right; ++x) {
        detailed += distance(at(picture, x, y), median.data()) > detail_threshold;
      }
    }
    return static_cast<double>(detailed) / cells.count();
  }

  std::string manifest_identity_name(const std::string_view xml) {
    for (auto tag = xml.find("<Identity"); tag != std::string_view::npos; tag = xml.find("<Identity", tag + 1)) {
      const auto after = tag + std::string_view("<Identity").size();
      if (after >= xml.size() || !std::isspace(static_cast<unsigned char>(xml[after]))) {
        continue;
      }
      const auto body = xml.substr(after, xml.find('>', after) - after);
      for (auto name = body.find("Name"); name != std::string_view::npos; name = body.find("Name", name + 1)) {
        if (name == 0 || !std::isspace(static_cast<unsigned char>(body[name - 1]))) {
          continue;
        }
        const auto open = body.find_first_not_of(" \t\r\n=", name + 4);
        if (open == std::string_view::npos || (body[open] != '"' && body[open] != '\'')) {
          continue;
        }
        const auto close = body.find(body[open], open + 1);
        if (close != std::string_view::npos) {
          return std::string(body.substr(open + 1, close - open - 1));
        }
      }
    }
    return {};
  }

  bool package_has_name(const std::string_view package_full_name, const std::string_view name) {
    return !name.empty() && equal_ignoring_case(package_full_name.substr(0, package_full_name.find('_')), name);
  }

  const char *state_name(const state_e state) {
    switch (state) {
      case state_e::no_window:
        return "no game window";
      case state_e::window_too_small:
        return "game window too small";
      case state_e::window_covered:
        return "game window behind another window";
      case state_e::under_taskbar:
        return "game window under the taskbar";
      case state_e::waiting_for_picture:
        return "game window has no captured picture yet";
      case state_e::unchanged:
        return "game window has not changed the picture";
      case state_e::blank:
        return "game window is blank";
      case state_e::ready:
        return "game window has a picture";
    }
    return "unknown";
  }

  state_e classify(const observation_t &observation, const double required_coverage, const bool painted) {
    if (!observation.window_present) {
      return state_e::no_window;
    }
    if (observation.coverage < required_coverage) {
      return state_e::window_too_small;
    }
    if (observation.covered > maximum_covered) {
      return state_e::window_covered;
    }
    if (!observation.detail || (!observation.changed && !observation.baseline_missing)) {
      return state_e::waiting_for_picture;
    }
    if (!painted && !observation.baseline_blank && observation.changed && *observation.changed < minimum_changed) {
      return state_e::unchanged;
    }
    if (*observation.detail < minimum_detail) {
      return state_e::blank;
    }
    return observation.under_taskbar && required_coverage >= fullscreen_coverage ? state_e::under_taskbar : state_e::ready;
  }

  bool blanked(const observation_t &observation) {
    return observation.detail && *observation.detail < minimum_detail && observation.changed && *observation.changed >= minimum_blanked;
  }

  reveal_t::result_e reveal_t::update(const observation_t &observation) {
    state_ = classify(observation, required_coverage_);
    // Only this window, for as long as it stays in place: another one starts without a picture.
    if (state_ < state_e::under_taskbar || observation.window != window_) {
      blank_changed_.reset();
    }
    window_ = observation.window;
    if (state_ >= state_e::unchanged && blanked(observation)) {
      blank_changed_ = observation.changed;
    }
    // Windows can show the desktop again after a blank screen, and then nearly nothing differs.
    const bool painted = blank_changed_ && observation.changed && *observation.changed >= *blank_changed_ / 2;
    state_ = classify(observation, required_coverage_, painted);
    if (revealed_) {
      return result_e::done;
    }
    if (state_ != state_e::under_taskbar || observation.frozen) {
      under_taskbar_since_.reset();
    } else if (!under_taskbar_since_) {
      under_taskbar_since_ = observation.now;
    } else if (observation.now - *under_taskbar_since_ >= maximum_taskbar_wait) {
      revealed_ = true;
      return result_e::reveal;
    }
    if (state_ != state_e::ready) {
      ready_since_.reset();
    } else if (!ready_since_) {
      ready_since_ = observation.now;
    }
    if (ready_since_ && observation.now - *ready_since_ >= required_ready_time) {
      revealed_ = true;
      return result_e::reveal;
    }
    // Keep watching after the timeout: a later signal shows the timeout was too short.
    if (!timed_out_ && observation.now - start_ >= (observation.window_present ? loading_timeout : reveal_timeout)) {
      timed_out_ = true;
      return result_e::timeout;
    }
    return result_e::waiting;
  }

  bool message_t::update(const activity_t &activity) {
    auto next = message_e::starting;
    if (activity.frozen_since && activity.now - *activity.frozen_since >= not_responding_delay) {
      next = message_e::not_responding;
    } else if (activity.dialog_since && activity.now - *activity.dialog_since >= dialog_delay) {
      next = message_e::needs_attention;
    } else if (!activity.game_window && activity.store_idle_since && activity.now - *activity.store_idle_since >= attention_delay) {
      next = message_e::needs_attention;
    } else if (activity.anti_cheat && activity.now - activity.game_window_since.value_or(start_) < slow_anti_cheat_delay) {
      next = message_e::starting_anti_cheat;
    } else if (activity.now - activity.game_window_since.value_or(start_) >= taking_longer_delay) {
      // Each new game window is progress, so it gets its own time before it counts as slow.
      next = message_e::taking_longer;
    } else if (activity.game_window) {
      next = message_e::loading;
    } else if (activity.store_idle_since) {
      next = message_e::waiting_for_store;
    }
    if (next != candidate_) {
      candidate_ = next;
      candidate_since_ = activity.now;
    }
    if (candidate_ == shown_ || activity.now - candidate_since_ < message_settle_time) {
      return false;
    }
    shown_ = candidate_;
    return true;
  }

  closing_t::result_e closing_t::update(const observation_t &observation) {
    if (!observation.other_window) {
      other_window_since_.reset();
    } else if (!other_window_since_) {
      other_window_since_ = observation.now;
    } else if (observation.now - *other_window_since_ >= other_window_delay) {
      return result_e::other_window;
    }
    if (observation.running && !observation.full_screen_window && observation.now - start_ >= windowless_limit) {
      return result_e::still_running;
    }
    return result_e::hide;
  }

  std::string_view store_name(const std::string_view file_name, const std::string_view package_full_name) {
    constexpr std::array<std::pair<std::string_view, std::string_view>, 3> packages {{
      {"Microsoft.GamingApp", "Xbox"},
      {"Microsoft.GamingServices", "Xbox"},
      {"Microsoft.WindowsStore", "Microsoft Store"},
    }};
    for (const auto &[package, store] : packages) {
      if (package_has_name(package_full_name, package)) {
        return store;
      }
    }
    constexpr std::array<std::pair<std::string_view, std::string_view>, 9> programs {{
      {"steam.exe", "Steam"},
      {"steamwebhelper.exe", "Steam"},
      {"EpicGamesLauncher.exe", "Epic Games"},
      {"GalaxyClient.exe", "GOG Galaxy"},
      {"EADesktop.exe", "EA app"},
      {"EALauncher.exe", "EA app"},
      {"upc.exe", "Ubisoft Connect"},
      {"UbisoftConnect.exe", "Ubisoft Connect"},
      {"Battle.net.exe", "Battle.net"},
    }};
    for (const auto &[program, store] : programs) {
      if (equal_ignoring_case(file_name, program)) {
        return store;
      }
    }
    return {};
  }
}  // namespace platf::launch_reveal::policy
