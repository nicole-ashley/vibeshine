/**
 * @file src/launch_splash_scene.cpp
 * @brief Chooses what an application's launch splash shows from its settings.
 */
#include "launch_splash_scene.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <utility>

namespace launch_splash {
  bool has_splash(const app_settings_t &app, const global_settings_t &global) {
    return global.enabled && app.mode != "off";
  }

  std::optional<art::source_t> choose_source(const app_settings_t &app, const global_settings_t &global, std::vector<std::string> artwork) {
    std::erase(artwork, std::string {});
    if (!has_splash(app, global)) {
      return std::nullopt;
    }
    art::source_t source;
    source.hide_name = app.hide_name;
    source.color = art::parse_color(global.color).value_or(source.color);
    if (app.mode == "plain") {
      source.color = art::parse_color(app.color).value_or(source.color);
      return source;
    }
    if (app.mode == "image" && !app.image.empty()) {
      source.image_path = app.image;
      source.chosen_by_user = true;
    } else if (!global.image.empty() && (global.always_use_image || artwork.empty())) {
      source.image_path = global.image;
      source.chosen_by_user = true;
    } else if (!artwork.empty()) {
      source.image_path = artwork.front();
      artwork.erase(artwork.begin());
    }
    source.fallbacks = std::move(artwork);
    return source;
  }

  std::uint32_t steam_app_id(const std::string_view command) {
    std::string text(command);
    std::ranges::transform(text, text.begin(), [](const unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    for (const std::string_view start : {"steam://rungameid/", "steam://run/", "steam://launch/", "-applaunch "}) {
      const auto position = text.find(start);
      if (position == std::string::npos) {
        continue;
      }
      const auto *digits = text.data() + position + start.size();
      const auto *end = text.data() + text.size();
      while (digits != end && *digits == ' ') {
        ++digits;
      }
      std::uint64_t id = 0;
      if (std::from_chars(digits, end, id).ec != std::errc {}) {
        continue;
      }
      // Non-Steam shortcuts are launched with their ID in the upper half.
      if ((id & 0xffffffff) == 0x02000000 && id >> 63 != 0) {
        id >>= 32;
      }
      if (id <= std::numeric_limits<std::uint32_t>::max()) {
        return static_cast<std::uint32_t>(id);
      }
    }
    return 0;
  }

  std::uint32_t steam_app_id(const std::string_view command, const std::vector<std::string> &detached) {
    auto id = steam_app_id(command);
    for (auto next = detached.begin(); id == 0 && next != detached.end(); ++next) {
      id = steam_app_id(*next);
    }
    return id;
  }

  std::uint32_t parse_steam_id(const std::string_view text) {
    std::uint32_t id = 0;
    std::from_chars(text.data(), text.data() + text.size(), id);
    return id;
  }

  texts_t load_texts(const std::filesystem::path &locale_directory, const std::string &locale) {
    texts_t texts;
    const std::array<std::pair<const char *, std::string *>, 9> entries {{
      {"starting", &texts.starting},
      {"waiting_for_store", &texts.waiting_for_store},
      {"loading", &texts.loading},
      {"needs_attention", &texts.needs_attention},
      {"something_needs_attention", &texts.something_needs_attention},
      {"taking_longer", &texts.taking_longer},
      {"not_responding", &texts.not_responding},
      {"closing", &texts.closing},
      {"press_any_button", &texts.press_any_button},
    }};
    // The language comes from the configuration file, so it must not become a path.
    if (locale.empty() || locale.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != std::string::npos) {
      return texts;
    }
    std::ifstream file(locale_directory / (locale + ".json"), std::ios::binary);
    const auto root = nlohmann::json::parse(file, nullptr, false);
    if (!root.is_object() || !root.contains("launch_splash") || !root["launch_splash"].is_object()) {
      return texts;
    }
    const auto &translations = root["launch_splash"];
    for (const auto &[key, text] : entries) {
      if (translations.contains(key) && translations[key].is_string() && !translations[key].get<std::string>().empty()) {
        *text = translations[key].get<std::string>();
      }
    }
    return texts;
  }
}  // namespace launch_splash
