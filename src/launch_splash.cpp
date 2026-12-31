/**
 * @file src/launch_splash.cpp
 * @brief The picture shown in the stream while an application starts.
 */
#include "launch_splash.h"

#include "logging.h"

#include <algorithm>
#include <cmath>

namespace launch_splash {
  namespace {
    std::mutex g_mutex;
    std::optional<splash_t> g_splash;
    std::uint64_t g_launch {0};

    float progress(const clock::duration elapsed, const clock::duration total) {
      return std::clamp(std::chrono::duration<float>(elapsed) / std::chrono::duration<float>(total), 0.0f, 1.0f);
    }

    // Fast at first, then settles gently.
    float ease_out_cubic(const float progress) {
      const float left = 1.0f - progress;
      return 1.0f - left * left * left;
    }

    std::string replaced(std::string text, const std::string_view name, const std::string_view value) {
      for (auto at = text.find(name); at != std::string::npos; at = text.find(name, at + value.size())) {
        text.replace(at, name.size(), value);
      }
      return text;
    }
  }  // namespace

  bool offers_reveal(const message_e message) {
    return message == message_e::needs_attention || message == message_e::taking_longer || message == message_e::not_responding;
  }

  std::string texts_t::format(const message_e message, const std::string_view game, const std::string_view store) const {
    const auto &text = [&]() -> const std::string & {
      switch (message) {
        case message_e::waiting_for_store:
          return waiting_for_store;
        case message_e::starting_anti_cheat:
          return starting;
        case message_e::loading:
          return loading;
        case message_e::needs_attention:
          return needs_attention;
        case message_e::taking_longer:
          return taking_longer;
        case message_e::not_responding:
          return not_responding;
        case message_e::closing:
          return closing;
        case message_e::starting:
          break;
      }
      return starting;
    }();
    // "Starting {game}…" also names an anti-cheat program.
    return replaced(replaced(text, "{store}", store), "{game}", message == message_e::starting_anti_cheat ? store : game);
  }

  splash_t::splash_t(const std::uint64_t launch, scene_t scene, const clock::time_point now):
      launch_(launch),
      scene_(std::make_shared<const scene_t>(std::move(scene))),
      start_(now) {}

  void splash_t::set_message(const message_e message, const std::string_view store) {
    message_ = message;
    store_ = store;
  }

  bool splash_t::reveal(const clock::time_point now) {
    if (revealed_) {
      return false;
    }
    revealed_ = now;
    return true;
  }

  bool splash_t::cover(const clock::time_point now) {
    if (showing(now)) {
      return false;
    }
    closing_ = true;
    limit_ = closing_hard_limit;
    start_ = now;
    first_drawn_.reset();
    last_drawn_.reset();
    revealed_.reset();
    message_ = message_e::closing;
    return true;
  }

  void splash_t::end(const clock::time_point now) {
    limit_ = now - start_ + closing_limit;
  }

  bool splash_t::press(const clock::time_point now) {
    return first_drawn_ && now - *first_drawn_ >= press_grace && holds_input(now) && reveal(now);
  }

  std::optional<frame_t> splash_t::frame(const clock::time_point now) const {
    const auto revealed = revealed_.value_or(start_ + limit_);
    if (now - revealed >= fade_time) {
      return std::nullopt;
    }
    frame_t frame;
    frame.launch = launch_;
    frame.scene = scene_;
    frame.message = scene_->texts.format(message_, scene_->game, store_);
    if (offers_reveal(message_)) {
      frame.hint = scene_->texts.press_any_button;
    }
    frame.brightness = first_drawn_ ? ease_out_cubic(progress(now - *first_drawn_, fade_in_time)) : 0.0f;
    frame.opacity = 1.0f - ease_out_cubic(progress(now - revealed, fade_time));
    frame.spinner_opacity = progress(now - start_ - spinner_delay, spinner_fade_time);
    const auto elapsed = std::max(now - start_, clock::duration::zero());
    frame.spinner_turn = std::chrono::duration<float>(elapsed % spinner_turn_time) / std::chrono::duration<float>(spinner_turn_time);
    return frame;
  }

  void splash_t::mark_drawn(const clock::time_point now) {
    if (!first_drawn_) {
      first_drawn_ = now;
    }
    last_drawn_ = now;
  }

  bool splash_t::showing(const clock::time_point now) const {
    return !revealed_ && now - start_ < limit_;
  }

  bool splash_t::holds_input(const clock::time_point now) const {
    return showing(now) && last_drawn_ && now - *last_drawn_ < drawn_recently;
  }

  std::uint64_t show(scene_t scene) {
    BOOST_LOG(info) << "Launch splash: showing for \"" << scene.game << '"';
    std::lock_guard lock(g_mutex);
    g_splash.emplace(++g_launch, std::move(scene), clock::now());
    return g_launch;
  }

  void set_message(const std::uint64_t launch, const message_e message, const std::string_view store) {
    std::lock_guard lock(g_mutex);
    if (g_splash && launch == g_launch) {
      g_splash->set_message(message, store);
    }
  }

  void reveal(const std::uint64_t launch, const std::string_view reason) {
    std::lock_guard lock(g_mutex);
    if (g_splash && launch == g_launch && g_splash->reveal(clock::now())) {
      BOOST_LOG(info) << "Launch splash: revealing the application: " << reason;
    }
  }

  bool showing(const std::uint64_t launch) {
    std::lock_guard lock(g_mutex);
    return g_splash && launch == g_launch && g_splash->showing(clock::now());
  }

  bool cover(const std::uint64_t launch) {
    std::lock_guard lock(g_mutex);
    return g_splash && launch == g_launch && g_splash->cover(clock::now());
  }

  void remove() {
    std::lock_guard lock(g_mutex);
    g_splash.reset();
  }

  void release() {
    std::lock_guard lock(g_mutex);
    const auto now = clock::now();
    if (g_splash && g_splash->closing() && g_splash->showing(now)) {
      g_splash->end(now);
    } else {
      g_splash.reset();
    }
  }

  std::optional<frame_t> current() {
    std::lock_guard lock(g_mutex);
    return g_splash ? g_splash->frame(clock::now()) : std::nullopt;
  }

  void mark_drawn() {
    std::lock_guard lock(g_mutex);
    if (g_splash) {
      g_splash->mark_drawn(clock::now());
    }
  }

  bool holds_input() {
    std::lock_guard lock(g_mutex);
    return g_splash && g_splash->holds_input(clock::now());
  }

  void press() {
    std::lock_guard lock(g_mutex);
    if (g_splash && g_splash->press(clock::now())) {
      BOOST_LOG(info) << "Launch splash: revealing the application: a client pressed a button";
    }
  }
}  // namespace launch_splash
