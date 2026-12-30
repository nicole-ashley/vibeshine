/**
 * @file src/launch_splash_scene.h
 * @brief Chooses what an application's launch splash shows from its settings.
 */
#pragma once

#include "launch_splash.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace launch_splash {
  /**
   * @brief Settings of the application, straight from apps.json.
   */
  struct app_settings_t {
    std::string mode {"auto"};  // "auto", "image", "plain" or "off". Anything else means "auto".
    std::string image;
    std::string color;
  };

  struct global_settings_t {
    bool enabled {true};
    std::string image;
    bool always_use_image {false};
    std::string color {"#181a1f"};
  };

  /**
   * @param artwork The application's own artwork, best first. Empty strings are ignored.
   * @return Nothing when the application should not have a splash.
   */
  std::optional<art::source_t> choose_source(const app_settings_t &app, const global_settings_t &global, std::vector<std::string> artwork);

  /**
   * @brief Read the splash's sentences from the web interface's translations.
   *
   * Missing files and sentences fall back to English.
   */
  texts_t load_texts(const std::filesystem::path &locale_directory, const std::string &locale);
}  // namespace launch_splash
