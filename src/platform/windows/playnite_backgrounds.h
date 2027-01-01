/**
 * @file src/platform/windows/playnite_backgrounds.h
 * @brief Keeps the background pictures of Playnite's games for the launch splash.
 */
#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace platf::playnite::sync {
  /**
   * @brief The file with a game's background picture.
   *
   * Starts a download in the background when Playnite only has a web address. Until that
   * is finished the returned file does not exist.
   */
  std::optional<std::string> background_file(const std::string &game_id, const std::optional<std::string> &background, const std::filesystem::path &covers_root);
}  // namespace platf::playnite::sync
