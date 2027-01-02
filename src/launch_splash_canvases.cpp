/**
 * @file src/launch_splash_canvases.cpp
 * @brief Keeps the finished pictures of the running application's launch splash.
 */
#include "launch_splash_canvases.h"

#include <utility>

namespace launch_splash {
  canvases_t::canvases_t(load_t load, compose_t compose):
      load_(std::move(load)),
      compose_(std::move(compose)) {}

  void canvases_t::prepare(const std::uint64_t launch, std::shared_ptr<const scene_t> scene, const int width, const int height) {
    // Letting go of unfinished work waits for it, so that has to happen after unlocking.
    std::deque<entry_t> outdated;
    artwork_future outdated_artwork;
    std::lock_guard lock(mutex_);
    start_launch(launch, outdated, outdated_artwork);
    find_or_start(std::move(scene), width, height);
  }

  canvases_t::canvas_ptr canvases_t::get(const std::uint64_t launch, std::shared_ptr<const scene_t> scene, const int width, const int height) {
    {
      std::unique_lock lock(mutex_);
      if (launch < launch_) {
        // An encoder can still show the previous launch for a moment.
        lock.unlock();
        return std::make_shared<const art::canvas_t>(compose_(*scene, load_(*scene), width, height));
      }
    }
    std::deque<entry_t> outdated;
    artwork_future outdated_artwork;
    artwork_future used_artwork;
    std::shared_future<canvas_ptr> canvas;
    {
      std::lock_guard lock(mutex_);
      start_launch(launch, outdated, outdated_artwork);
      canvas = find_or_start(std::move(scene), width, height);
      // Large, and hardly ever needed again.
      used_artwork = std::exchange(artwork_, {});
    }
    return canvas.get();
  }

  void canvases_t::clear() {
    std::deque<entry_t> outdated;
    artwork_future outdated_artwork;
    std::lock_guard lock(mutex_);
    outdated.swap(entries_);
    outdated_artwork = std::exchange(artwork_, {});
  }

  void canvases_t::start_launch(const std::uint64_t launch, std::deque<entry_t> &outdated, artwork_future &outdated_artwork) {
    if (launch != launch_) {
      launch_ = launch;
      outdated.swap(entries_);
      outdated_artwork = std::exchange(artwork_, {});
    }
  }

  std::shared_future<canvases_t::canvas_ptr> canvases_t::find_or_start(std::shared_ptr<const scene_t> scene, const int width, const int height) {
    for (const auto &entry : entries_) {
      if (entry.width == width && entry.height == height) {
        return entry.canvas;
      }
    }
    if (!artwork_.valid()) {
      artwork_ = std::async(std::launch::async, [this, scene] {
        return std::make_shared<const artwork_t>(load_(*scene));
      });
    }
    std::shared_future<canvas_ptr> canvas = std::async(std::launch::async, [this, scene = std::move(scene), future = artwork_, width, height]() mutable {
      // The finished work keeps its captures, so the artwork must not stay in one.
      const auto artwork = std::exchange(future, {});
      return std::make_shared<const art::canvas_t>(compose_(*scene, *artwork.get(), width, height));
    });
    entries_.push_back({width, height, canvas});
    if (entries_.size() > maximum_entries) {
      entries_.pop_front();
    }
    return canvas;
  }
}  // namespace launch_splash
