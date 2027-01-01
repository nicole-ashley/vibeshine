/**
 * @file src/launch_splash_canvases.h
 * @brief Keeps the finished pictures of the running application's launch splash.
 */
#pragma once

#include "launch_splash.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>

namespace launch_splash {
  /**
   * @brief Clients and rebuilt encoders often need the same picture, and the closing splash needs it at once. Thread safe.
   */
  class canvases_t {
  public:
    using canvas_ptr = std::shared_ptr<const art::canvas_t>;

    struct artwork_t {
      art::source_t source;  // The picture that could be read, which can be a fallback.
      art::image_t image;
    };

    using load_t = std::function<artwork_t(const scene_t &scene)>;
    using compose_t = std::function<art::canvas_t(const scene_t &scene, const artwork_t &artwork, int width, int height)>;

    /**
     * @param load Reads the artwork, which takes longest. Both run on threads of their own.
     */
    canvases_t(load_t load, compose_t compose);

    /**
     * @brief Start on a picture before anyone needs it.
     *
     * Also keeps the artwork until the first `get`, in case that wants another size.
     */
    void prepare(std::uint64_t launch, std::shared_ptr<const scene_t> scene, int width, int height);

    /**
     * @brief The finished picture. Waits for it if necessary.
     */
    canvas_ptr get(std::uint64_t launch, std::shared_ptr<const scene_t> scene, int width, int height);

    /**
     * @brief Free everything. Pictures that are in use stay valid.
     */
    void clear();

  private:
    struct entry_t {
      int width;
      int height;
      std::shared_future<canvas_ptr> canvas;
    };

    using artwork_future = std::shared_future<std::shared_ptr<const artwork_t>>;

    static constexpr std::size_t maximum_entries = 4;

    std::shared_future<canvas_ptr> find_or_start(std::shared_ptr<const scene_t> scene, int width, int height);
    void start_launch(std::uint64_t launch, std::deque<entry_t> &outdated, artwork_future &outdated_artwork);

    load_t load_;
    compose_t compose_;
    std::mutex mutex_;
    std::uint64_t launch_ {0};
    artwork_future artwork_;
    std::deque<entry_t> entries_;
  };
}  // namespace launch_splash
