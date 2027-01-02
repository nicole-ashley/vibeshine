/**
 * @file src/platform/windows/launch_splash_start.cpp
 * @brief Chooses the artwork for an application's launch splash and shows it.
 */
#include "launch_splash_start.h"

#include "launch_splash_renderer.h"
#include "src/config.h"
#include "src/launch_splash_scene.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "src/platform/windows/ipc/misc_utils.h"
#include "src/process.h"
#include "src/steam_artwork.h"
#include "src/steam_integration.h"

#include <filesystem>

namespace platf::launch_splash_start {
  launch_reveal::target_t show(const proc::ctx_t &app, const std::int64_t width, const std::int64_t height) {
    ::launch_splash::remove();
    launch_reveal::target_t target {
      .name = app.name,
      .playnite_id = app.playnite_id,
      .install_dir = app.steam_install_dir,
      .any_window = app.launch_splash_any_window,
    };
    const ::launch_splash::app_settings_t app_settings {app.launch_splash, app.launch_splash_image, app.launch_splash_color, app.launch_splash_hide_name};
    const ::launch_splash::global_settings_t global_settings {config::launch_splash.enabled, config::launch_splash.image, config::launch_splash.image_always, config::launch_splash.color};
    const bool launches_something = !app.playnite_id.empty() || !app.cmd.empty() || !app.detached.empty();
    if (!launches_something || !::launch_splash::has_splash(app_settings, global_settings) || dxgi::is_secure_desktop_active()) {
      return target;
    }
    std::string cover;
    if (!::launch_splash::art::is_placeholder(app.image_path)) {
      cover = proc::validate_app_image_path(app.image_path);
      if (cover == DEFAULT_APP_IMAGE_PATH) {
        cover.clear();
      }
    }
    std::string steam_hero;
    auto steam_app_id = ::launch_splash::parse_steam_id(app.steam_id);
    if (steam_app_id == 0 && app.playnite_id.empty()) {
      // An application that was added by hand can start a Steam game too.
      steam_app_id = ::launch_splash::steam_app_id(app.cmd, app.detached);
      try {
        if (const auto game = steam::find_installed(steam_app_id)) {
          steam::artwork::cache_hero(*game, appdata());
          target.install_dir = dxgi::wide_to_utf8(game->install_dir.wstring());
        }
      } catch (const std::exception &e) {
        BOOST_LOG(warning) << "Launch splash: could not look up Steam game " << steam_app_id << ": " << e.what();
      }
    }
    if (steam::is_shortcut(steam_app_id)) {
      try {
        target.shortcut_program = dxgi::wide_to_utf8(steam::shortcut_program(steam_app_id).wstring());
      } catch (const std::exception &e) {
        BOOST_LOG(warning) << "Launch splash: could not look up Steam shortcut " << steam_app_id << ": " << e.what();
      }
    }
    if (steam_app_id != 0) {
      const auto hero = steam::artwork::hero_cache_path(appdata(), steam_app_id);
      std::error_code ec;
      if (std::filesystem::is_regular_file(hero, ec)) {
        steam_hero = dxgi::wide_to_utf8(hero.wstring());
      }
    }
    auto source = ::launch_splash::choose_source(app_settings, global_settings, {app.playnite_background_path, steam_hero, cover, app.playnite_icon_path});
    const std::filesystem::path locales {SUNSHINE_ASSETS_DIR "/web/v2/assets/locale"};
    target.launch = ::launch_splash::show({app.name, std::move(*source), ::launch_splash::load_texts(locales, config::sunshine.locale)});
    if (const auto frame = ::launch_splash::current()) {
      // Clients can ask for any size, but no encoder goes beyond this.
      constexpr auto maximum_side = 8192;
      if (width > 0 && height > 0 && width <= maximum_side && height <= maximum_side) {
        launch_splash_renderer::prepare_canvas(*frame, static_cast<int>(width), static_cast<int>(height));
      }
    }
    return target;
  }
}  // namespace platf::launch_splash_start
