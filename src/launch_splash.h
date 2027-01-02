/**
 * @file src/launch_splash.h
 * @brief The picture shown in the stream while an application starts, and again when it closes.
 *
 * There is one splash per application launch, shared by every client that views it.
 * Encoders draw what `current()` returns; a platform detector decides when to reveal
 * the application. Nothing here depends on a platform.
 */
#pragma once

#include "launch_splash_art.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace launch_splash {
  using clock = std::chrono::steady_clock;

  constexpr std::chrono::milliseconds fade_in_time {600};
  constexpr std::chrono::milliseconds fade_time {300};
  // Fast launches should not flash a spinner.
  constexpr std::chrono::seconds spinner_delay {1};
  constexpr std::chrono::milliseconds spinner_fade_time {300};
  constexpr std::chrono::milliseconds spinner_turn_time {800};
  constexpr std::chrono::milliseconds frame_interval {33};
  // The button that started the application in the client can still be held.
  constexpr std::chrono::seconds press_grace {1};
  // Input is only held back while a client can see why.
  constexpr std::chrono::milliseconds drawn_recently {500};
  // Safety net in case no detector ever decides.
  constexpr std::chrono::minutes hard_limit {3};
  constexpr std::chrono::seconds closing_hard_limit {90};
  // How long the desktop stays hidden once the application has ended, if the stream goes on.
  constexpr std::chrono::seconds closing_limit {20};

  enum class message_e {
    starting,
    waiting_for_store,
    starting_anti_cheat,
    loading,
    needs_attention,
    taking_longer,
    not_responding,
    closing,
  };

  /**
   * @brief Whether a message invites the viewer to look behind the splash.
   */
  bool offers_reveal(message_e message);

  /**
   * @brief Translated sentences. `{store}` is replaced. The picture already names the application.
   */
  struct texts_t {
    std::string starting {"Launching, just a moment…"};
    std::string waiting_for_store {"Waiting for {store}…"};
    std::string loading {"Loading, please wait…"};
    std::string needs_attention {"{store} may need your attention"};
    std::string something_needs_attention {"Something may need your attention"};
    std::string taking_longer {"This is taking a while…"};
    std::string not_responding {"Something may have gone wrong"};
    std::string closing {"Closing, just a moment…"};
    std::string press_any_button {"Press any button to show the screen"};

    /**
     * @param store The store, anti-cheat program or system that the message is about, or an empty string for the application.
     */
    [[nodiscard]] std::string format(message_e message, std::string_view store) const;
  };

  struct scene_t {
    std::string game;
    art::source_t source;
    texts_t texts;
  };

  struct frame_t {
    std::uint64_t launch {0};
    std::shared_ptr<const scene_t> scene;
    std::string message;
    std::string hint;  // Empty unless a press would help.
    float brightness {1.0f};  // Rises from black when the splash is first seen.
    float opacity {1.0f};
    float spinner_opacity {0.0f};
    float spinner_turn {0.0f};  // 0 to 1.
  };

  /**
   * @brief The state of one splash. Times are passed in so that it can be tested.
   */
  class splash_t {
  public:
    splash_t(std::uint64_t launch, scene_t scene, clock::time_point now);

    void set_message(message_e message, std::string_view store);

    /**
     * @brief Fade to the application. Has no effect once the splash has been revealed or has timed out.
     * @return Whether this call started the fade.
     */
    bool reveal(clock::time_point now);

    /**
     * @brief Hide the screen again because the application closed.
     * @return Whether this call did it.
     */
    bool cover(clock::time_point now);

    /**
     * @brief The application has ended, so the stream should end soon too.
     */
    void end(clock::time_point now);

    [[nodiscard]] bool closing() const {
      return closing_;
    }

    /**
     * @brief Handle a press from a client.
     * @return Whether it revealed the application.
     */
    bool press(clock::time_point now);

    /**
     * @brief What to draw, or nothing once the fade has finished.
     */
    [[nodiscard]] std::optional<frame_t> frame(clock::time_point now) const;

    void mark_drawn(clock::time_point now);

    /**
     * @brief Whether nothing has revealed the application yet.
     */
    [[nodiscard]] bool showing(clock::time_point now) const;

    [[nodiscard]] bool holds_input(clock::time_point now) const;

  private:
    std::uint64_t launch_;
    std::shared_ptr<const scene_t> scene_;
    clock::time_point start_;
    bool closing_ {false};
    clock::duration limit_ {hard_limit};
    std::optional<clock::time_point> first_drawn_;
    std::optional<clock::time_point> last_drawn_;
    std::optional<clock::time_point> revealed_;
    message_e message_ {message_e::starting};
    std::string store_;
  };

  // The splash of the running application. All functions are thread safe.

  /**
   * @brief Show a new splash, replacing any earlier one.
   * @return Identifies this launch in the calls below, so that a late caller cannot affect the next one.
   */
  std::uint64_t show(scene_t scene);
  void set_message(std::uint64_t launch, message_e message, std::string_view store = {});
  void reveal(std::uint64_t launch, std::string_view reason);

  /**
   * @brief Whether this launch's splash still hides the screen.
   */
  bool showing(std::uint64_t launch);

  /**
   * @brief Hide the screen again because the application closed.
   * @return Whether this call did it.
   */
  bool cover(std::uint64_t launch);

  /**
   * @brief Remove the splash at once.
   */
  void remove();

  /**
   * @brief Remove the splash because the application ended, unless it hides the screen until the stream ends too.
   */
  void release();

  std::optional<frame_t> current();
  void mark_drawn();
  bool holds_input();
  void press();
}  // namespace launch_splash
