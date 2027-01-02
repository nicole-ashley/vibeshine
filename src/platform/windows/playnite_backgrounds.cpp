/**
 * @file src/platform/windows/playnite_backgrounds.cpp
 * @brief Keeps the background pictures of Playnite's games for the launch splash.
 */
#include "playnite_backgrounds.h"

#include "src/httpcommon.h"
#include "src/logging.h"
#include "src/platform/windows/image_convert.h"
#include "src/platform/windows/playnite_sync_policy.h"

#include <chrono>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace platf::playnite::sync {
  namespace {
    struct background_download_t {
      std::string game_id;
      std::string url;
      std::filesystem::path file;
    };

    void download_background(const background_download_t &download) {
      constexpr http::download_limits_t limits {30s, 32 * 1024 * 1024};
      std::error_code ec;
      auto temporary = download.file;
      temporary += ".download";
      if (!http::download_file(download.url, temporary.string(), CURL_SSLVERSION_TLSv1_2, limits) || platf::img::image_pixel_width(temporary.wstring()) <= 0) {
        BOOST_LOG(warning) << "Playnite sync: could not download the background picture of game " << download.game_id;
        std::filesystem::remove(temporary, ec);
        return;
      }
      // Drop the pictures of earlier addresses.
      const auto prefix = "playnite_background_" + download.game_id + "_";
      std::vector<std::filesystem::path> outdated;
      for (const auto &entry : std::filesystem::directory_iterator(download.file.parent_path(), ec)) {
        if (entry.path().filename().string().starts_with(prefix) && entry.path() != temporary) {
          outdated.push_back(entry.path());
        }
      }
      for (const auto &path : outdated) {
        std::filesystem::remove(path, ec);
      }
      std::filesystem::rename(temporary, download.file, ec);
    }

    /**
     * @brief Downloads one at a time on its own thread. Tries every address once per run of the host.
     */
    class background_downloads_t {
    public:
      void add(background_download_t download) {
        std::lock_guard lock(mutex_);
        if (!seen_.insert(download.file.string()).second) {
          return;
        }
        queue_.push_back(std::move(download));
        if (!running_) {
          std::thread([this] {
            run();
          }).detach();
          running_ = true;
        }
      }

    private:
      void run() {
        while (true) {
          background_download_t next;
          {
            std::lock_guard lock(mutex_);
            if (queue_.empty()) {
              running_ = false;
              return;
            }
            next = std::move(queue_.front());
            queue_.pop_front();
          }
          try {
            download_background(next);
          } catch (const std::exception &e) {
            BOOST_LOG(warning) << "Playnite sync: background download failed: " << e.what();
          }
        }
      }

      std::mutex mutex_;
      std::deque<background_download_t> queue_;
      std::set<std::string> seen_;
      bool running_ {false};
    };
  }  // namespace

  std::optional<std::string> background_file(const std::string &game_id, const std::optional<std::string> &background, const std::filesystem::path &covers_root) {
    if (!background) {
      return std::nullopt;
    }
    const auto cached = policy::background_cache_path(game_id, *background, covers_root);
    if (cached.empty()) {
      return background->find("://") == std::string::npos ? *background : std::string {};
    }
    std::error_code ec;
    if (!std::filesystem::exists(cached, ec)) {
      // Never destroyed: a download may still run while the host exits.
      static auto *downloads = new background_downloads_t;
      downloads->add({game_id, *background, cached});
    }
    return cached.generic_string();
  }
}  // namespace platf::playnite::sync
