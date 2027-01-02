/**
 * @file src/platform/windows/launch_reveal.cpp
 * @brief Watches an application: when to reveal it after its launch, and when to hide the desktop as it closes.
 */
#include "launch_reveal.h"

#include "ipc/misc_utils.h"
#include "launch_reveal_frames.h"
#include "launch_reveal_game_window.h"
#include "launch_reveal_processes.h"
#include "launch_reveal_windows.h"
#include "src/launch_splash.h"
#include "src/logging.h"
#include "utf_utils.h"

#include <algorithm>
#include <condition_variable>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>
#include <winrt/base.h>

namespace platf::launch_reveal {
  using namespace std::chrono_literals;

  namespace {
    constexpr auto poll_interval = 100ms;
    // While the application runs, the encoders do the urgent part.
    constexpr auto playing_interval = 250ms;
    constexpr auto playing_scan_interval = 2s;
    // Windows are polled, so a frame this fresh may already show the new window.
    constexpr auto baseline_margin = 300ms;
    constexpr auto frame_history = 3s;
    // Without an earlier picture, a blank one only counts as the desktop after this long.
    constexpr auto unknown_baseline_delay = 1s;

    std::string percent(const std::optional<double> value) {
      return value ? std::format("{:.0f}%", *value * 100) : "unknown";
    }

    // When a window was first seen, and the picture from just before.
    struct sighting_t {
      policy::clock::time_point time;
      std::shared_ptr<const frame_t> before;
      // Not new, so it shows its own picture and not the desktop.
      bool already_open {false};
    };

    class watcher_t {
    public:
      explicit watcher_t(target_t target):
          target_(target),
          processes_(std::move(target)),
          start_(policy::clock::now()),
          reveal_(start_, target_.any_window ? policy::minimum_window_coverage : policy::fullscreen_coverage),
          thread_([this](const std::stop_token stop) {
            try {
              run(stop);
            } catch (const std::exception &e) {
              BOOST_LOG(warning) << "Launch reveal: stopped watching: " << e.what();
              ::launch_splash::reveal(target_.launch, "watching failed");
            }
            watch_frames(false);
          }) {}

    private:
      void run(const std::stop_token stop) {
        // Reading whose window it is needs COM.
        const bool initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        const auto leave = util::fail_guard([initialized] {
          if (initialized) {
            CoUninitialize();
          }
        });
        processes_.refresh_game();
        for (const auto &window : enumerate_windows(processes_, {})) {
          known_windows_.try_emplace(window.handle, sighting_t {start_, nullptr, true});
        }
        std::mutex mutex;
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        while (!stop.stop_requested()) {
          step();
          wake.wait_for(lock, stop, phase_ == phase_e::playing ? playing_interval : poll_interval, [] {
            return false;
          });
        }
      }

      enum class phase_e {
        launching,
        playing,
        closing,
      };

      void step() {
        now_ = policy::clock::now();
        switch (phase_) {
          case phase_e::launching:
            if (poll()) {
              start_playing();
            }
            break;
          case phase_e::playing:
            // The frame around a Store application can outlive it, without being on screen.
            if (game_process_ && WaitForSingleObject(game_process_.get(), 0) == WAIT_OBJECT_0) {
              game_process_ended();
            }
            cover_if_closed();
            if (::launch_splash::showing(target_.launch)) {
              start_closing();
            } else if (now_ - last_scan_ >= playing_scan_interval) {
              find_window_to_watch();
            }
            break;
          case phase_e::closing:
            if (!::launch_splash::showing(target_.launch) || poll_closing()) {
              start_playing();
            }
            break;
        }
      }

      void start_playing() {
        if (phase_ == phase_e::launching && !game_window_) {
          const auto front = GetForegroundWindow();
          const auto name = window_class(front);
          log(std::format("no window of the application was found; in front: {} [class {}, application ID \"{}\"]", file_name(processes_.process(content_process(front, name)).exe), name, application_id(front)));
        }
        phase_ = phase_e::playing;
        processes_.keep_for(30s);
        watch_frames(false);
        if (!frames_.empty()) {
          display_ = frames_.newest()->display;
        }
        find_window_to_watch();
      }

      /**
       * @brief Watch the window whose closing would leave the desktop on screen.
       */
      void find_window_to_watch() {
        last_scan_ = now_;
        processes_.refresh_game();
        auto windows = enumerate_windows(processes_, {});
        // The splash may have gone before the application opened.
        if (!was_full_screen_ && now_ - start_ < policy::loading_timeout) {
          remember_windows(windows);
          if (adopt_unknown_window(windows)) {
            windows = enumerate_windows(processes_, {});
          }
        }
        std::vector<policy::app_window_t> app_windows;
        std::vector<const window_t *> matches;
        for (auto window = windows.begin(); window != windows.end(); ++window) {
          if (window->process.matched_by.empty() || !on_streamed_display(window->handle)) {
            continue;
          }
          app_windows.push_back({window->area.size(), is_covered(windows, window)});
          matches.push_back(&*window);
        }
        const auto index = policy::window_to_watch(app_windows, was_full_screen_);
        if (!index) {
          // It may have closed just now.
          if (!cover_if_closed()) {
            forget_game_window();
          }
          return;
        }
        const auto *game = matches[*index];
        was_full_screen_ |= game->area.size() >= policy::fullscreen_coverage;
        if (watched_game_window() == game->handle) {
          return;
        }
        DWORD owner = 0;
        GetWindowThreadProcessId(game->handle, &owner);
        game_process_.attach(OpenProcess(SYNCHRONIZE, FALSE, game->pid));
        watch_game_window(game->handle, owner, MonitorFromWindow(game->handle, MONITOR_DEFAULTTONEAREST), target_.launch);
        log(std::format("watching for {} to close", file_name(game->process.exe)));
      }

      static bool is_covered(const std::vector<window_t> &windows, const std::vector<window_t>::const_iterator window) {
        return std::any_of(windows.begin(), window, [&](const window_t &above) {
          return !above.passive && above.process.matched_by.empty() && policy::intersect(above.area, window->area).size() > policy::maximum_covered;
        });
      }

      /**
       * @brief Without any window of the application, take a new one that fills the screen.
       * @return Whether it did.
       */
      bool adopt_unknown_window(const std::vector<window_t> &windows) {
        if (processes_.has_adopted() || std::ranges::any_of(windows, [](const window_t &window) {
              return !window.process.matched_by.empty() && window.area.size() >= policy::minimum_window_coverage;
            })) {
          return false;
        }
        std::vector<policy::unknown_window_t> unknown;
        for (auto window = windows.begin(); window != windows.end(); ++window) {
          const auto &[exe, package, matched_by] = window->process;
          const auto name = file_name(exe);
          const bool eligible = !window->passive && matched_by.empty() && on_streamed_display(window->handle) &&
                                policy::can_be_application(name, policy::store_name(name, package)) && (!is_part_of_windows(exe) || window->window_class == store_frame_class);
          unknown.push_back({window->area.size(), is_covered(windows, window), eligible, known_windows_.at(window->handle).time});
        }
        const auto index = policy::window_to_adopt(unknown, start_, now_);
        if (!index) {
          return false;
        }
        const auto &window = windows[*index];
        // All Store applications share one program for their frames.
        if (window.window_class == store_frame_class && is_part_of_windows(window.process.exe)) {
          processes_.adopt_frame(window.handle);
        } else {
          processes_.adopt_program(window.process.exe);
        }
        log(std::format("no window is known to belong to the application, so watching {} [class {}]", file_name(window.process.exe), window.window_class));
        return true;
      }

      // Anything but the desktop, a launcher or an overlay.
      bool application_may_be_in_front() {
        const auto front = GetForegroundWindow();
        const auto &[exe, package, matched_by] = processes_.process(content_process(front, window_class(front)));
        const auto name = file_name(exe);
        // The frame around a Store application is a part of Windows.
        return policy::can_be_application(name, policy::store_name(name, package)) && (!is_part_of_windows(exe) || name == "ApplicationFrameHost.exe");
      }

      bool on_streamed_display(HWND window) const {
        MONITORINFO monitor {};
        monitor.cbSize = sizeof(monitor);
        // The position stays when an application changes the resolution.
        return !display_ || (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) && monitor.rcMonitor.left == display_->left && monitor.rcMonitor.top == display_->top);
      }

      void start_closing() {
        phase_ = phase_e::closing;
        processes_.keep_for(2s);
        closing_ = policy::closing_t(now_);
        reveal_ = policy::reveal_t(now_, policy::fullscreen_coverage);
        frames_ = policy::history_t<std::shared_ptr<const frame_t>>(frame_history);
        baseline_.reset();
        baseline_late_ = false;
        game_window_ = {};
        game_first_seen_.reset();
        forget_frame();
        known_windows_.clear();
        for (const auto &window : enumerate_windows(processes_, display_)) {
          known_windows_.try_emplace(window.handle, sighting_t {now_, nullptr, true});
        }
        watch_frames(true);
      }

      /**
       * @return Whether the screen is shown again.
       */
      bool poll_closing() {
        if (platf::dxgi::is_secure_desktop_active()) {
          return finish("Windows is showing a secure screen");
        }
        take_frame();
        processes_.refresh_game();
        const auto frame = frames_.empty() ? nullptr : frames_.newest();
        const auto windows = enumerate_windows(processes_, frame ? std::optional(frame->display) : display_);
        remember_windows(windows);
        const auto observation = observe(windows, frame);

        policy::closing_t::observation_t closing;
        closing.now = now_;
        closing.running = game_process_ && WaitForSingleObject(game_process_.get(), 0) == WAIT_TIMEOUT;
        closing.full_screen_window = observation.window_present && observation.coverage >= policy::fullscreen_coverage;
        DWORD owner = 0;
        GetWindowThreadProcessId(game_window_, &owner);
        closing.reopened = closing.full_screen_window && !observation.frozen && observation.covered <= policy::maximum_covered && owner == watched_game_owner();
        closing.other_window = std::ranges::any_of(windows, [](const window_t &window) {
          return is_crash_report(window) || (!window.process.matched_by.empty() && window.area.size() < policy::fullscreen_coverage && (is_message_box(window) || window.area.size() >= policy::minimum_window_coverage));
        });
        if (reveal_.update(observation) == policy::reveal_t::result_e::reveal) {
          return finish("the application has opened another window");
        }
        const auto result = closing_.update(closing);
        const auto message = result == policy::closing_t::result_e::slow ? policy::message_e::taking_longer : policy::message_e::closing;
        ::launch_splash::set_message(target_.launch, closing.full_screen_window ? policy::message_e::loading : message);
        switch (result) {
          case policy::closing_t::result_e::reopened:
            return finish("the application goes on in another window");
          case policy::closing_t::result_e::other_window:
            return finish("a launcher or message is open");
          case policy::closing_t::result_e::still_running:
            return finish("the application runs on without a window");
          case policy::closing_t::result_e::ended:
            return finish("the stream goes on after the application ended");
          default:
            return false;
        }
      }

      void remember_windows(const std::vector<window_t> &windows) {
        for (const auto &window : windows) {
          const bool is_new = !known_windows_.contains(window.handle);
          if (is_new) {
            known_windows_.emplace(window.handle, sighting_t {now_, frames_.at(now_ - baseline_margin).value_or(nullptr)});
          }
          if (is_new && !window.passive && window.process.matched_by.empty()) {
            last_new_window_ = now_;
          }
        }
      }

      /**
       * @return Whether the splash is gone.
       */
      bool poll() {
        if (!::launch_splash::showing(target_.launch)) {
          return true;
        }
        if (platf::dxgi::is_secure_desktop_active()) {
          return finish("Windows is showing a secure screen");
        }
        take_frame();
        processes_.refresh_game();

        const auto frame = frames_.empty() ? nullptr : frames_.newest();
        const auto display = frame ? std::optional(frame->display) : std::nullopt;
        auto windows = enumerate_windows(processes_, display);
        remember_windows(windows);
        if (adopt_unknown_window(windows)) {
          windows = enumerate_windows(processes_, display);
          remember_windows(windows);
        }

        auto observation = observe(windows, frame);
        track_freeze();
        observation.frozen = frozen_since_.has_value();
        find_anti_cheat(observation);
        const auto activity = read_activity(windows, observation.window_present);
        update_message(activity);
        if (policy::launcher_waits(activity)) {
          return finish("a launcher waits for the player");
        }
        if (movement_.update(now_, frame ? &frame->cells : nullptr, !observation.window_present && application_may_be_in_front())) {
          return finish("the application cannot be found, but something fills the screen and moves");
        }
        const auto previous = reveal_.state();
        const auto result = reveal_.update(observation);
        if (reveal_.state() != previous) {
          log(std::format("{} (window {} of display, changed {}, detail {}, covered {})", policy::state_name(reveal_.state()), percent(observation.coverage), percent(observation.changed), percent(observation.detail), percent(observation.covered)));
        }
        switch (result) {
          case policy::reveal_t::result_e::reveal:
            return finish("the application has drawn its first picture");
          case policy::reveal_t::result_e::timeout:
            return finish(std::format("timeout, {}", policy::state_name(reveal_.state())));
          default:
            return false;
        }
      }

      bool finish(const std::string &reason) {
        log("revealing");
        ::launch_splash::reveal(target_.launch, reason);
        return true;
      }

      void track_freeze() {
        if (game_window_) {
          freeze_window_ = game_window_;
        }
        // Keep asking about the last game window: Windows can swap a frozen one for a stand-in.
        const bool frozen = freeze_window_ && IsWindow(freeze_window_) && IsHungAppWindow(freeze_window_);
        if (frozen && !frozen_since_) {
          frozen_since_ = now_;
          log("the game window stopped responding");
        } else if (!frozen && frozen_since_) {
          log(std::format("the game window {} after {:.1f}s", IsWindow(freeze_window_) ? "responds again" : "closed", std::chrono::duration<double>(now_ - *frozen_since_).count()));
          frozen_since_.reset();
        }
      }

      void find_anti_cheat(const policy::observation_t &observation) {
        if (!observation.window_present || observation.coverage >= policy::maximum_anti_cheat_coverage) {
          anti_cheat_ = {};
          return;
        }
        if (now_ - anti_cheat_checked_ < 1s) {
          return;
        }
        anti_cheat_checked_ = now_;
        const auto found = std::ranges::find_if(policy::anti_cheats, [](const auto &entry) {
          return platf::dxgi::is_process_running(entry.program);
        });
        const auto name = found == policy::anti_cheats.end() ? std::string_view {} : found->name;
        if (name != anti_cheat_ && !name.empty()) {
          log(std::format("{} is running ({})", name, utf_utils::to_utf8(found->program)));
        }
        anti_cheat_ = name;
      }

      policy::activity_t read_activity(const std::vector<window_t> &windows, const bool game_window) {
        std::string_view store;
        const auto foreground = GetForegroundWindow();
        for (const auto &window : windows) {
          if (window.handle == foreground && window.process.matched_by.empty()) {
            store = policy::store_name(file_name(window.process.exe), window.process.package);
          }
        }
        if (store.empty()) {
          store_since_.reset();
        } else if (!store_since_ || store != store_) {
          store_ = store;
          store_since_ = now_;
        }
        track(dialog_since_, std::ranges::any_of(windows, [](const window_t &window) {
                return !window.process.matched_by.empty() && (is_message_box(window) || (window.area.size() < policy::fullscreen_coverage && blocks_its_owner(window.handle)));
              }),
              "the application shows a message box");
        // An older one is not about this launch.
        track(system_dialog_since_, std::ranges::any_of(windows, [this](const window_t &window) {
                return is_system_error(window) && known_windows_.at(window.handle).time > start_;
              }),
              "Windows shows a message box");
        watch_for_prompt(windows);
        policy::activity_t activity;
        activity.now = now_;
        activity.game_window = game_window || frozen_since_;
        if (game_first_seen_) {
          activity.game_window_since = game_window_since_;
        }
        activity.frozen_since = frozen_since_;
        activity.dialog_since = dialog_since_;
        activity.system_dialog_since = system_dialog_since_;
        activity.likely_dialog_since = likely_dialog_since_;
        activity.idle_since = idle_since_;
        activity.idle_coverage = idle_coverage_;
        activity.anti_cheat = !anti_cheat_.empty();
        if (store_since_) {
          activity.store_idle_since = std::max(*store_since_, last_new_window_);
        }
        return activity;
      }

      void update_message(const policy::activity_t &activity) {
        if (message_.update(activity)) {
          std::string_view subject = store_;
          if (message_.shown() == policy::message_e::starting_anti_cheat) {
            subject = anti_cheat_;
          } else if (message_.waiting() == policy::waiting_e::game) {
            subject = {};
          } else if (message_.waiting() == policy::waiting_e::windows) {
            subject = "Windows";
          }
          if (message_.shown() == policy::message_e::needs_attention) {
            log(std::format("{} may need attention", subject.empty() ? std::string_view(target_.name) : subject));
          }
          ::launch_splash::set_message(target_.launch, message_.shown(), subject);
        }
      }

      void track(std::optional<policy::clock::time_point> &since, const bool present, const std::string_view text) {
        if (!present) {
          since.reset();
        } else if (!since) {
          since = now_;
          log(std::string(text));
        }
      }

      /**
       * @brief Look for signs that the application's small window waits for the player.
       */
      void watch_for_prompt(const std::vector<window_t> &windows) {
        likely_dialog_since_.reset();
        idle_since_.reset();
        const auto window = std::ranges::find_if(windows, [](const window_t &entry) {
          return !entry.process.matched_by.empty() && !entry.passive;
        });
        if (window == windows.end() || window->area.size() >= policy::fullscreen_coverage) {
          prompt_window_ = {};
          return;
        }
        if (window->handle != prompt_window_) {
          prompt_window_ = window->handle;
          prompt_logged_ = false;
          quietness_ = {};
        }
        const auto still_since = stillness_.update(now_, reinterpret_cast<std::uintptr_t>(window->handle), window->area, frames_.empty() ? nullptr : &frames_.newest()->cells);
        const bool message = looks_like_message(window->handle);
        if (message) {
          likely_dialog_since_ = still_since;
        }
        // Listing all processes would only slow down an application that is visibly loading.
        if (!still_since || now_ - *still_since < policy::usage_interval) {
          quietness_ = {};
        } else if (quietness_.due(now_)) {
          quietness_.update(now_, processes_.read_usage());
        }
        if (still_since && quietness_.since()) {
          idle_since_ = std::max(*still_since, *quietness_.since());
          idle_coverage_ = window->area.size();
        }
        if (!prompt_logged_ && still_since && now_ - *still_since >= policy::launcher_delay) {
          prompt_logged_ = true;
          log(std::format("small window of {} is still (window {} of display, {}, processor {}, {:.0f} KB/s)", file_name(window->process.exe), percent(window->area.size()), message ? "looks like a message" : "does not look like a message", percent(quietness_.cpu()), quietness_.bytes() / 1024));
        }
      }

      policy::observation_t observe(const std::vector<window_t> &windows, const std::shared_ptr<const frame_t> &frame) {
        policy::observation_t result;
        result.now = now_;
        // EnumWindows order is top to bottom, so everything before the game is above it.
        auto game = windows.end();
        for (auto it = windows.begin(); it != windows.end(); ++it) {
          if (!it->process.matched_by.empty() && it->area.size() > 0 && (game == windows.end() || it->area.size() > game->area.size())) {
            game = it;
          }
        }
        if (game == windows.end()) {
          game_window_ = {};
          return result;
        }

        // A window can be on screen for a while before it is known to belong to the game.
        const auto &sighting = known_windows_.at(game->handle);
        if (!game_first_seen_) {
          game_first_seen_ = sighting.time;
        }
        if (!baseline_) {
          baseline_ = sighting.before;
        }
        if (game->handle != game_window_) {
          game_window_ = game->handle;
          game_window_since_ = sighting.time;
          log(std::format("application window: {} [class {}], matched by {}", file_name(game->process.exe), game->window_class, game->process.matched_by));
        }

        result.window_present = true;
        result.window = reinterpret_cast<std::uintptr_t>(game->handle);
        result.window_since = game_window_since_;
        result.coverage = game->area.size();
        for (auto above = windows.begin(); above != game; ++above) {
          if (!above->passive && above->process.matched_by.empty()) {
            const auto share = policy::intersect(above->area, game->area).size() / game->area.size();
            result.covered = std::max(result.covered, share);
            // A hidden taskbar still leaves a line of a few pixels.
            result.under_taskbar |= share > 0.005 && (above->window_class == "Shell_TrayWnd" || above->window_class == "Shell_SecondaryTrayWnd");
          }
        }
        // Allow for the polling delay: the window can be older than its first sighting.
        if (frame && frame->time >= game_window_since_ - poll_interval) {
          const auto detail = policy::detail_share(frame->cells, game->area);
          const bool waited = now_ - *game_first_seen_ >= unknown_baseline_delay;
          // A new window can show the desktop until the application draws.
          if (!baseline_ && !sighting.already_open && (detail >= policy::minimum_detail || waited)) {
            baseline_ = frame;
            baseline_late_ = true;
            log("no picture from before the application window; comparing with the first one");
          }
          if (baseline_) {
            result.detail = detail;
            result.changed = policy::changed_share(baseline_->cells, frame->cells, game->area);
            result.baseline_blank = policy::detail_share(baseline_->cells, game->area) < policy::minimum_detail;
          } else if (waited) {
            result.detail = detail;
          }
        }
        result.baseline_late = baseline_late_;
        result.baseline_missing = !baseline_ || (frame && (baseline_->cells.width != frame->cells.width || baseline_->cells.height != frame->cells.height));
        return result;
      }

      void take_frame() {
        const auto frame = newest_frame();
        if (!frame || frame->time < start_ || (!frames_.empty() && frames_.newest() == frame)) {
          return;
        }
        if (!first_picture_.usable(now_, frame->cells)) {
          return;
        }
        frames_.push(frame->time, frame);
      }

      void log(const std::string &text) const {
        BOOST_LOG(info) << "Launch reveal: +" << std::format("{:.1f}s ", std::chrono::duration<double>(now_ - start_).count()) << text;
      }

      target_t target_;
      processes_t processes_;
      policy::clock::time_point start_;
      policy::clock::time_point now_ {start_};
      policy::reveal_t reveal_;
      phase_e phase_ {phase_e::launching};
      policy::closing_t closing_ {start_};
      policy::clock::time_point last_scan_ {};
      std::optional<RECT> display_;
      winrt::handle game_process_;
      bool was_full_screen_ {false};
      HWND freeze_window_ {};
      std::optional<policy::clock::time_point> frozen_since_;
      policy::message_t message_ {start_};
      std::string store_;
      std::optional<policy::clock::time_point> store_since_;
      std::optional<policy::clock::time_point> dialog_since_;
      std::optional<policy::clock::time_point> system_dialog_since_;
      std::optional<policy::clock::time_point> likely_dialog_since_;
      std::optional<policy::clock::time_point> idle_since_;
      double idle_coverage_ {0};
      policy::stillness_t stillness_;
      policy::movement_t movement_;
      policy::quietness_t quietness_;
      HWND prompt_window_ {};
      bool prompt_logged_ {false};
      policy::clock::time_point last_new_window_ {start_};
      std::string_view anti_cheat_;
      policy::clock::time_point anti_cheat_checked_ {};
      std::map<HWND, sighting_t> known_windows_;

      HWND game_window_ {};
      policy::clock::time_point game_window_since_ {};
      std::optional<policy::clock::time_point> game_first_seen_;
      policy::first_picture_t first_picture_;
      policy::history_t<std::shared_ptr<const frame_t>> frames_ {frame_history};
      std::shared_ptr<const frame_t> baseline_;
      bool baseline_late_ {false};

      // Last member: it uses all of the above.
      std::jthread thread_;
    };

    std::mutex g_watcher_mutex;
    std::unique_ptr<watcher_t> g_watcher;
  }  // namespace

  void begin(target_t target) {
    std::lock_guard lock(g_watcher_mutex);
    g_watcher.reset();
    forget_launched_program();
    forget_game_window();
    forget_frame();
    const auto launch = target.launch;
    watch_frames(true);
    try {
      g_watcher = std::make_unique<watcher_t>(std::move(target));
    } catch (const std::exception &e) {
      watch_frames(false);
      BOOST_LOG(warning) << "Launch reveal: could not start watching: " << e.what();
      ::launch_splash::reveal(launch, "watching failed");
    }
  }

  void end() {
    std::lock_guard lock(g_watcher_mutex);
    g_watcher.reset();
    forget_launched_program();
    cover_if_open();
  }
}  // namespace platf::launch_reveal
