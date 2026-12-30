/**
 * @file src/launch_splash_scene.cpp
 * @brief Chooses what an application's launch splash shows from its settings.
 */
#include "launch_splash_scene.h"

#include <array>
#include <fstream>
#include <nlohmann/json.hpp>
#include <utility>

namespace launch_splash {
  std::optional<art::source_t> choose_source(const app_settings_t &app, const global_settings_t &global, std::vector<std::string> artwork) {
    std::erase(artwork, std::string {});
    if (!global.enabled || app.mode == "off") {
      return std::nullopt;
    }
    art::source_t source;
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

  texts_t load_texts(const std::filesystem::path &locale_directory, const std::string &locale) {
    texts_t texts;
    const std::array<std::pair<const char *, std::string *>, 8> entries {{
      {"starting", &texts.starting},
      {"waiting_for_store", &texts.waiting_for_store},
      {"loading", &texts.loading},
      {"needs_attention", &texts.needs_attention},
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
