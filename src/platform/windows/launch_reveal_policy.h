/**
 * @file src/platform/windows/launch_reveal_policy.h
 * @brief Value-only decisions for "has the launched game drawn its first picture yet?".
 */
#pragma once

#include "src/launch_splash.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace platf::launch_reveal::policy {
  using clock = std::chrono::steady_clock;

  // A window smaller than this share of the display cannot reveal the stream.
  constexpr double minimum_window_coverage = 0.05;
  // Share of the display that counts as full screen. Leaves room for DWM rounding.
  constexpr double fullscreen_coverage = 0.98;
  // Share of the window's area that must differ from the pre-window picture.
  constexpr double minimum_changed = 0.30;
  // Share of the window's interior that must differ from its median colour. Low enough
  // for a small logo on black, and well above a mouse cursor.
  constexpr double minimum_detail = 0.005;
  // Share that must differ from the pre-window picture to prove that a blank window covers it.
  constexpr double minimum_blanked = 0.02;
  // Title bars, the taskbar and launcher pop-ups sit at the edges and are not the game's picture.
  constexpr double ignored_side = 0.0625;
  constexpr double ignored_top_and_bottom = 0.0834;
  // A game window hidden behind another window by more than this cannot reveal.
  constexpr double maximum_covered = 0.50;
  // The picture has to last: windows flash other content while they open and resize.
  constexpr std::chrono::milliseconds required_ready_time {500};
  constexpr std::chrono::seconds reveal_timeout {45};
  // A visible game window means that the game is loading, so it gets longer. Each new one is
  // progress, so the time starts again.
  constexpr std::chrono::seconds loading_timeout {120};
  // Windows leaves the taskbar above a full-screen game that is too busy to respond.
  // Waited for only this long once the game responds, in case the taskbar is stuck there.
  constexpr std::chrono::seconds maximum_taskbar_wait {15};
  // How long the first picture may count as the desktop when nothing was captured before the window.
  constexpr std::chrono::seconds maximum_baseline_doubt {10};
  // A display that has just been set up can be black before it shows the desktop.
  constexpr std::chrono::seconds first_blank_delay {1};

  /**
   * @brief Tightly packed 8-bit RGB picture.
   */
  struct picture_t {
    int width {0};
    int height {0};
    std::vector<std::uint8_t> rgb;

    [[nodiscard]] bool valid() const {
      return width > 0 && height > 0 && rgb.size() == static_cast<std::size_t>(width) * height * 3;
    }
  };

  /**
   * @brief Part of a display, in 0..1 display-relative coordinates.
   */
  struct area_t {
    double left {0};
    double top {0};
    double right {1};
    double bottom {1};

    [[nodiscard]] double size() const {
      return right > left && bottom > top ? (right - left) * (bottom - top) : 0.0;
    }
  };

  area_t intersect(const area_t &a, const area_t &b);

  /**
   * @brief Undo the rotation of a captured display.
   * @param turns How many quarter turns the display is rotated, 0 to 3.
   */
  picture_t upright(picture_t captured, int turns);

  /**
   * @brief Box-average a picture down to at most `maximum_width` columns.
   */
  picture_t shrink(const picture_t &source, int maximum_width);

  /**
   * @brief Share of `area` whose colour differs between the two pictures.
   * @return `std::nullopt` when the pictures cannot be compared.
   */
  std::optional<double> changed_share(const picture_t &before, const picture_t &after, const area_t &area);

  /**
   * @brief Share of the interior of `area` that differs from its median colour. Near zero for a blank window.
   */
  double detail_share(const picture_t &picture, const area_t &area);

  /**
   * @brief Read the package name from an AppxManifest.xml or MicrosoftGame.config document.
   */
  std::string manifest_identity_name(std::string_view xml);

  /**
   * @brief Whether a package full name (`Name_Version_Arch_Resource_Publisher`) has this name.
   */
  bool package_has_name(std::string_view package_full_name, std::string_view name);

  /**
   * @brief Recent values by time, always keeping one from before the kept period.
   *
   * A still screen produces no new pictures, so the newest old one can be many
   * seconds old and is still what the display showed until the next arrived.
   */
  template<class T>
  class history_t {
  public:
    explicit history_t(const clock::duration kept):
        kept_(kept) {}

    void push(const clock::time_point time, T value) {
      entries_.emplace_back(time, std::move(value));
      while (entries_.size() > 1 && entries_[1].first <= time - kept_) {
        entries_.pop_front();
      }
    }

    /**
     * @brief The newest value that is not newer than `time`.
     */
    [[nodiscard]] std::optional<T> at(const clock::time_point time) const {
      std::optional<T> result;
      for (const auto &[entry_time, value] : entries_) {
        if (entry_time <= time) {
          result = value;
        }
      }
      return result;
    }

    [[nodiscard]] bool empty() const {
      return entries_.empty();
    }

    [[nodiscard]] const T &newest() const {
      return entries_.back().second;
    }

  private:
    clock::duration kept_;
    std::deque<std::pair<clock::time_point, T>> entries_;
  };

  struct observation_t {
    clock::time_point now;
    bool window_present {false};
    std::uintptr_t window {0};
    std::optional<clock::time_point> window_since {};
    double coverage {0};
    double covered {0};
    bool under_taskbar {false};
    bool frozen {false};
    // Absent when no captured picture is newer than the window.
    std::optional<double> changed;
    std::optional<double> detail;
    // No picture from before the window exists, so `changed` can never be known.
    bool baseline_missing {false};
    // The picture from before the window was one plain colour here.
    bool baseline_blank {false};
    // That picture is from after the window appeared, so the application may have drawn it.
    bool baseline_late {false};
  };

  enum class state_e {
    no_window,
    window_too_small,
    window_covered,
    under_taskbar,
    waiting_for_picture,
    unchanged,
    blank,
    ready,
  };

  const char *state_name(state_e state);

  /**
   * @brief Skips a blank screen at the start of the capture, unless it lasts.
   *
   * Compared with a blank picture, the desktop would look like the application's first picture.
   */
  class first_picture_t {
  public:
    bool usable(clock::time_point now, const picture_t &picture);

  private:
    std::optional<clock::time_point> blank_since_;
    bool usable_ {false};
  };

  /**
   * @param painted Whether the window is known to have replaced the picture from before it.
   */
  state_e classify(const observation_t &observation, double required_coverage, bool painted = false);

  /**
   * @brief Whether the window shows one plain colour where there was something else before.
   *
   * Logos on black barely change a dark desktop, but the black screen before them
   * shows how much changes when the desktop is gone.
   */
  bool blanked(const observation_t &observation);

  /**
   * @brief One reveal rule. Runs once: after it fires it stays revealed.
   */
  class reveal_t {
  public:
    reveal_t(clock::time_point start, double required_coverage):
        start_(start),
        required_coverage_(required_coverage) {}

    enum class result_e {
      waiting,
      reveal,
      timeout,
      done,
    };

    result_e update(observation_t observation);

    [[nodiscard]] state_e state() const {
      return state_;
    }

  private:
    clock::time_point start_;
    clock::time_point newest_window_ {start_};
    double required_coverage_;
    std::optional<clock::time_point> ready_since_;
    std::optional<clock::time_point> under_taskbar_since_;
    std::optional<clock::time_point> baseline_late_since_;
    std::uintptr_t window_ {0};
    // How much a blank screen from this window changed the picture.
    std::optional<double> blank_changed_;
    bool timed_out_ {false};
    bool revealed_ {false};
    state_e state_ {state_e::no_window};
  };

  using ::launch_splash::message_e;

  // A store that shows its window for this long without anything opening may want a click.
  constexpr std::chrono::seconds attention_delay {10};
  constexpr std::chrono::seconds taking_longer_delay {30};
  // Anti-cheat programs show a small window of their own while they start.
  constexpr double maximum_anti_cheat_coverage = 0.5;
  constexpr std::chrono::seconds slow_anti_cheat_delay {60};
  // A message box from the game waits for an answer.
  constexpr std::chrono::seconds dialog_delay {2};
  // Anti-cheat programs can show one of their own for some seconds, which closes by itself.
  constexpr std::chrono::seconds anti_cheat_dialog_delay {8};
  // A window that only looks like a message gets longer, in case it closes by itself.
  constexpr std::chrono::seconds likely_dialog_delay {5};
  // A launcher waits for the player once it has done nothing for this long.
  constexpr std::chrono::seconds launcher_delay {5};
  // An application that waits for someone uses less than this: a share of one processor
  // core, and bytes per second read, written and transferred.
  constexpr double maximum_quiet_cpu = 0.10;
  constexpr double maximum_quiet_bytes = 1024 * 1024;
  constexpr std::chrono::seconds usage_interval {1};
  // Games often freeze for a moment while loading. This is on top of the 5 seconds
  // that Windows waits before it calls a window unresponsive.
  constexpr std::chrono::seconds not_responding_delay {15};
  // Short steps must not flicker past.
  constexpr std::chrono::milliseconds message_settle_time {1500};

  /**
   * @brief Since when the picture inside a window has stood still.
   */
  class stillness_t {
  public:
    /**
     * @param picture The newest picture of the display, if any.
     * @return Absent while the picture is unknown.
     */
    std::optional<clock::time_point> update(clock::time_point now, std::uintptr_t window, const area_t &area, const picture_t *picture);

  private:
    std::uintptr_t window_ {0};
    picture_t reference_;
    std::optional<clock::time_point> since_;
  };

  // Share of the display that must move to count as movement, and how often it has to.
  constexpr double minimum_movement = 0.05;
  constexpr std::chrono::milliseconds movement_pause {1500};
  constexpr std::chrono::seconds required_movement_time {4};
  // A maximised launcher changes most of the display too, but leaves the taskbar.
  constexpr double minimum_filled = 0.50;
  constexpr double minimum_filled_edge = 0.20;

  /**
   * @brief Whether something fills the display and keeps moving, such as a video.
   *
   * For applications whose window cannot be found. Judges by the picture alone.
   */
  class movement_t {
  public:
    /**
     * @param picture The newest picture of the display, if any. The first one shows what was there before.
     * @param possible Whether the program in front can be the application.
     */
    bool update(clock::time_point now, const picture_t *picture, bool possible);

  private:
    picture_t before_;
    picture_t moved_;
    clock::time_point moved_at_ {};
    std::optional<clock::time_point> since_;
  };

  /**
   * @brief What a process has used since it started.
   */
  struct usage_t {
    std::chrono::nanoseconds cpu {0};
    std::uint64_t bytes {0};
  };

  /**
   * @brief Since when an application has done almost nothing.
   */
  class quietness_t {
  public:
    /**
     * @param processes The application's processes by id.
     */
    void update(clock::time_point now, std::map<std::uint32_t, usage_t> processes);

    [[nodiscard]] bool due(const clock::time_point now) const {
      return !last_ || now - *last_ >= usage_interval;
    }

    [[nodiscard]] std::optional<clock::time_point> since() const {
      return since_;
    }

    // Per second, between the last two updates.
    [[nodiscard]] double cpu() const {
      return cpu_;
    }

    [[nodiscard]] double bytes() const {
      return bytes_;
    }

  private:
    std::map<std::uint32_t, usage_t> processes_;
    std::optional<clock::time_point> last_;
    std::optional<clock::time_point> since_;
    double cpu_ {0};
    double bytes_ {0};
  };

  // Who may be waiting for the player.
  enum class waiting_e {
    store,
    game,
    windows,
  };

  struct activity_t {
    clock::time_point now;
    bool game_window {false};
    // When the game's current window first appeared, kept while it is hidden.
    std::optional<clock::time_point> game_window_since {};
    // When the store's window came to the front or a new window last opened, whichever is later.
    // Absent while no store window is in front.
    std::optional<clock::time_point> store_idle_since {};
    // An anti-cheat program runs while the game shows only a small window.
    bool anti_cheat {false};
    // Absent while the game shows no message box.
    std::optional<clock::time_point> dialog_since {};
    // Absent while the game's window responds.
    std::optional<clock::time_point> frozen_since {};
    // Absent while Windows shows no error of its own.
    std::optional<clock::time_point> system_dialog_since {};
    // A still window of the game that looks like a message: a title bar, but no way to resize or minimise it.
    std::optional<clock::time_point> likely_dialog_since {};
    // The game's small window stands still while the game does almost nothing.
    std::optional<clock::time_point> idle_since {};
    // Share of the display that this small window covers.
    double idle_coverage {0};
  };

  /**
   * @brief Whether the application's own launcher is open and waits for the player.
   *
   * Message boxes, pictures shown while loading and anti-cheat programs do not count.
   */
  bool launcher_waits(const activity_t &activity);

  /**
   * @brief The status that the splash shows. Says only what is known.
   */
  class message_t {
  public:
    explicit message_t(const clock::time_point start):
        start_(start) {}

    /**
     * @return Whether the shown message changed.
     */
    bool update(const activity_t &activity);

    [[nodiscard]] message_e shown() const {
      return shown_.first;
    }

    /**
     * @brief Who `needs_attention` is about.
     */
    [[nodiscard]] waiting_e waiting() const {
      return shown_.second;
    }

  private:
    using message_and_subject_t = std::pair<message_e, waiting_e>;

    clock::time_point start_;
    clock::time_point candidate_since_ {start_};
    message_and_subject_t candidate_ {message_e::starting, waiting_e::store};
    message_and_subject_t shown_ {candidate_};
  };

  /**
   * @brief The store or launcher that owns a window, or an empty string.
   * @param file_name The program's file name without its folder.
   * @param package_full_name The program's package, or an empty string.
   */
  std::string_view store_name(std::string_view file_name, std::string_view package_full_name);

  struct app_window_t {
    double coverage {0.0};
    bool covered {false};  // Another program's window is in front of it.
  };

  /**
   * @brief Pick the application's window whose closing would leave the desktop on screen.
   * @param windows The application's windows on the streamed display, front to back.
   * @param was_full_screen Whether the application has filled the display since it started.
   * @return Its index, or `std::nullopt` when there is none, or when closing one would leave another.
   */
  std::optional<std::size_t> window_to_watch(const std::vector<app_window_t> &windows, bool was_full_screen);

  // How long a new full-screen window may stay unexplained before it counts as the application.
  constexpr std::chrono::seconds unidentified_delay {3};

  struct unknown_window_t {
    double coverage {0.0};
    bool covered {false};  // Another program's window is in front of it.
    bool eligible {false};  // It takes input, and its program can be an application.
    clock::time_point first_seen;
  };

  /**
   * @brief Whether a program can be what was launched, when nothing says which one is.
   *
   * Launchers and overlays fill the screen too.
   * @param store What `store_name` says about the program.
   */
  bool can_be_application(std::string_view file_name, std::string_view store);

  /**
   * @brief Guess which window belongs to the application, when none is known to.
   * @param windows Windows on the streamed display that do not belong to it, front to back.
   * @param start When the application was launched.
   * @return Its index, or `std::nullopt` when there is none yet.
   */
  std::optional<std::size_t> window_to_adopt(const std::vector<unknown_window_t> &windows, clock::time_point start, clock::time_point now);

  // Some games take 20 seconds to end after their window has closed.
  constexpr std::chrono::seconds slow_close_delay {10};
  // An application that runs on without a window may need the screen.
  constexpr std::chrono::seconds windowless_limit {60};
  // Launchers and messages have to stay for this long to be shown.
  constexpr std::chrono::seconds other_window_delay {1};
  // A running application that fills the screen again only needs time to draw.
  constexpr std::chrono::milliseconds reopened_delay {500};

  /**
   * @brief Whether to show the screen again after the application's window closed.
   */
  class closing_t {
  public:
    struct observation_t {
      clock::time_point now;
      bool running {false};  // The program that owned the closed window.
      bool full_screen_window {false};
      // The same program fills the screen with another window, and nothing covers it.
      bool reopened {false};
      // A launcher, a message box or a crash report.
      bool other_window {false};
    };

    enum class result_e {
      hide,
      slow,  // Keep hiding the screen, and say how to see it.
      reopened,
      other_window,
      still_running,
      ended,
    };

    explicit closing_t(const clock::time_point start):
        start_(start) {}

    result_e update(const observation_t &observation);

  private:
    clock::time_point start_;
    std::optional<clock::time_point> other_window_since_;
    std::optional<clock::time_point> reopened_since_;
    std::optional<clock::time_point> ended_;
  };

  struct anti_cheat_t {
    const wchar_t *program;
    std::string_view name;
  };

  /**
   * @brief Anti-cheat systems with a start-up step of their own. The programs keep running during the game.
   */
  constexpr std::array<anti_cheat_t, 4> anti_cheats {{
    {L"EasyAntiCheat_EOS.exe", "Easy Anti-Cheat"},
    {L"EasyAntiCheat.exe", "Easy Anti-Cheat"},
    {L"BEService.exe", "BattlEye"},
    {L"BEService_x64.exe", "BattlEye"},
  }};
}  // namespace platf::launch_reveal::policy
