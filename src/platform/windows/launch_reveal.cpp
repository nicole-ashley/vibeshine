/**
 * @file src/platform/windows/launch_reveal.cpp
 * @brief Watches an application: when to reveal it after its launch, and when to hide the desktop as it closes.
 */
#include "launch_reveal.h"

#include "foreground_app.h"
#include "half_float.h"
#include "ipc/misc_utils.h"
#include "playnite_integration.h"
#include "src/launch_splash.h"
#include "src/logging.h"
#include "src/process.h"
#include "tools/playnite_launcher/focus_utils.h"
#include "utf_utils.h"

#include <algorithm>
#include <appmodel.h>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <dwmapi.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <propsys.h>
#include <psapi.h>
#include <shellapi.h>
#include <thread>
#include <vector>

namespace platf::launch_reveal {
  using namespace std::chrono_literals;

  namespace {
    constexpr auto poll_interval = 100ms;
    constexpr auto frame_interval = 200ms;
    // While the application runs, the encoders do the urgent part.
    constexpr auto playing_interval = 250ms;
    constexpr auto playing_scan_interval = 2s;
    // Windows are polled, so a frame this fresh may already show the new window.
    constexpr auto baseline_margin = 300ms;
    constexpr auto frame_history = 3s;
    // Without an earlier picture, a new window gets this long to draw over the desktop.
    constexpr auto unknown_baseline_delay = 1s;
    // Pictures are read back at one to two times this width.
    constexpr UINT minimum_picture_width = 128;
    constexpr int detection_width = 64;
    // PACKAGE_FULL_NAME_MAX_LENGTH plus the terminator; MinGW does not define it.
    constexpr std::size_t package_name_length = 128;
    // The window around a Store application. It belongs to ApplicationFrameHost.exe.
    constexpr std::string_view store_frame_class = "ApplicationFrameWindow";

    struct frame_t {
      policy::clock::time_point time;
      policy::picture_t cells;
      RECT display {};
    };

    std::atomic_bool g_watching {false};
    std::mutex g_frame_mutex;
    std::shared_ptr<const frame_t> g_frame;

    // The full-screen window that the encoders keep an eye on, or null.
    std::atomic<HWND> g_game_window {nullptr};
    std::atomic<DWORD> g_game_pid {0};
    std::atomic<HMONITOR> g_game_monitor {nullptr};
    std::atomic<std::uint64_t> g_game_launch {0};
    // What that costs.
    std::atomic<std::uint64_t> g_checks {0};
    std::atomic<std::int64_t> g_check_nanoseconds {0};

    void submit_frame(std::shared_ptr<const frame_t> frame) {
      std::lock_guard lock(g_frame_mutex);
      g_frame = std::move(frame);
    }

    // Preview-quality conversion only: 200-nit SDR white (2.5 in scRGB) maps to white.
    std::uint8_t scrgb_to_byte(const std::uint16_t half) {
      const float value = std::clamp(dxgi::half_to_float(half) / 2.5f, 0.0f, 1.0f);
      return static_cast<std::uint8_t>(std::lround(std::pow(value, 1.0f / 2.2f) * 255.0f));
    }

    bool read_pixel(const std::uint8_t *row, const UINT x, const DXGI_FORMAT format, std::uint8_t *rgb) {
      switch (format) {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
          rgb[0] = row[x * 4 + 2];
          rgb[1] = row[x * 4 + 1];
          rgb[2] = row[x * 4];
          return true;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
          std::copy_n(row + x * 4, 3, rgb);
          return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
          {
            std::uint32_t packed;
            std::memcpy(&packed, row + x * 4, sizeof(packed));
            rgb[0] = static_cast<std::uint8_t>((packed & 0x3FF) >> 2);
            rgb[1] = static_cast<std::uint8_t>(((packed >> 10) & 0x3FF) >> 2);
            rgb[2] = static_cast<std::uint8_t>(((packed >> 20) & 0x3FF) >> 2);
            return true;
          }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
          {
            std::array<std::uint16_t, 3> halves;
            std::memcpy(halves.data(), row + x * 8, sizeof(halves));
            std::transform(halves.begin(), halves.end(), rgb, scrgb_to_byte);
            return true;
          }
        default:
          return false;
      }
    }

    // Windows are placed that way.
    RECT relative_to_main_display(const RECT &rect) {
      const auto left = GetSystemMetrics(SM_XVIRTUALSCREEN);
      const auto top = GetSystemMetrics(SM_YVIRTUALSCREEN);
      return {rect.left + left, rect.top + top, rect.right + left, rect.bottom + top};
    }

    std::string percent(const std::optional<double> value) {
      return value ? std::format("{:.0f}%", *value * 100) : "unknown";
    }

    // Follows the links between WindowsApps and the folder a Store game is really in.
    std::string resolved_directory(const std::string &path) {
      winrt::file_handle handle {CreateFileW(utf_utils::from_utf8(path).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
      std::array<wchar_t, 1024> buffer {};
      if (!handle || GetFinalPathNameByHandleW(handle.get(), buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED) - 1 >= buffer.size() - 1) {
        return {};
      }
      const auto result = utf_utils::to_utf8(buffer.data());
      return result.starts_with("\\\\?\\") ? result.substr(4) : result;
    }

    std::string read_package_name(const std::filesystem::path &install_dir) {
      for (const auto *name : {L"AppxManifest.xml", L"MicrosoftGame.config"}) {
        std::ifstream file(install_dir / name, std::ios::binary);
        std::string text(64 * 1024, '\0');
        file.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
        if (auto identity = policy::manifest_identity_name(text); !identity.empty()) {
          return identity;
        }
      }
      return {};
    }

    struct process_t {
      std::string exe;
      std::string package;
      std::string matched_by;  // Empty when the process does not belong to the game.
    };

    // When a window was first seen, and the picture from just before.
    struct sighting_t {
      policy::clock::time_point time;
      std::shared_ptr<const frame_t> before;
    };

    struct window_t {
      HWND handle {};
      DWORD pid {0};
      policy::area_t area;  // Clipped to the display.
      std::string window_class;
      bool passive {false};
      process_t process;
    };

    std::string file_name(const std::string &path) {
      const auto slash = path.find_last_of("\\/");
      return slash == std::string::npos ? path : path.substr(slash + 1);
    }

    std::string window_class(HWND window) {
      std::array<wchar_t, 256> name {};
      const int length = GetClassNameW(window, name.data(), static_cast<int>(name.size()));
      return utf_utils::to_utf8(std::wstring(name.data(), static_cast<std::size_t>(std::max(length, 0))));
    }

    // A message that blocks the window it belongs to.
    bool blocks_its_owner(HWND window) {
      const auto owner = GetWindow(window, GW_OWNER);
      return owner && !IsWindowEnabled(owner);
    }

    // Closable, but neither resizable nor minimisable.
    bool looks_like_message(HWND window) {
      const auto style = GetWindowLongPtrW(window, GWL_STYLE);
      return (style & WS_CAPTION) == WS_CAPTION && (style & WS_SYSMENU) != 0 && (style & (WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) == 0;
    }

    /**
     * @brief Whether a window is a dialogue box that the player can answer.
     *
     * Some applications use a dialogue box without a title or buttons for a picture while they load.
     */
    bool is_message_box(const window_t &window) {
      if (window.window_class != "#32770") {
        return false;
      }
      if ((GetWindowLongPtrW(window.handle, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) {
        return true;
      }
      bool button = false;
      EnumChildWindows(window.handle, [](HWND child, LPARAM context) -> BOOL {
        if (IsWindowVisible(child) && _stricmp(window_class(child).c_str(), "Button") == 0) {
          *reinterpret_cast<bool *>(context) = true;
          return FALSE;
        }
        return TRUE;
      }, reinterpret_cast<LPARAM>(&button));
      return button;
    }

    bool is_part_of_windows(const std::string &exe) {
      std::array<wchar_t, MAX_PATH> windows {};
      const auto length = GetSystemWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
      return length > 0 && length < windows.size() && foreground_app::path_is_under_directory(exe, utf_utils::to_utf8(windows.data()));
    }

    // Such as a missing DLL, a crash or a blocked program.
    bool is_system_error(const window_t &window) {
      if (!window.process.matched_by.empty()) {
        return false;
      }
      if (_stricmp(file_name(window.process.exe).c_str(), "WerFault.exe") == 0) {
        return true;
      }
      return window.window_class == "#32770" && is_part_of_windows(window.process.exe);
    }

    std::optional<policy::usage_t> read_usage(const DWORD pid) {
      const winrt::handle process {OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
      FILETIME created {};
      FILETIME ended {};
      FILETIME kernel {};
      FILETIME user {};
      IO_COUNTERS io {};
      if (!process || !GetProcessTimes(process.get(), &created, &ended, &kernel, &user) || !GetProcessIoCounters(process.get(), &io)) {
        return std::nullopt;
      }
      const auto ticks = [](const FILETIME &time) {
        return (static_cast<std::int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
      };
      // In steps of 100 ns. Downloads count as "other" transfers.
      return policy::usage_t {std::chrono::nanoseconds((ticks(kernel) + ticks(user)) * 100), io.ReadTransferCount + io.WriteTransferCount + io.OtherTransferCount};
    }

    // Store apps can live inside a frame window owned by ApplicationFrameHost.exe.
    DWORD content_process(HWND window, const std::string &name) {
      DWORD host = 0;
      GetWindowThreadProcessId(window, &host);
      if (name != store_frame_class) {
        return host;
      }
      std::pair<DWORD, DWORD> search {host, host};
      EnumChildWindows(window, [](HWND child, LPARAM param) -> BOOL {
        auto &[own, found] = *reinterpret_cast<std::pair<DWORD, DWORD> *>(param);
        DWORD pid = 0;
        GetWindowThreadProcessId(child, &pid);
        if (pid != 0 && pid != own) {
          found = pid;
          return FALSE;
        }
        return TRUE;
      },
                       reinterpret_cast<LPARAM>(&search));
      return search.second;
    }

    /**
     * @brief The application that a window belongs to (`Name_Publisher!Application`), or an empty string.
     *
     * Full-screen Store applications are not inside their frame window, but the frame still says whose it is.
     */
    std::string application_id(HWND window) {
      // PKEY_AppUserModel_ID, which MinGW only declares.
      constexpr PROPERTYKEY key {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};
      winrt::com_ptr<IPropertyStore> properties;
      if (FAILED(SHGetPropertyStoreForWindow(window, __uuidof(IPropertyStore), properties.put_void()))) {
        return {};
      }
      PROPVARIANT value {};
      std::string result;
      if (SUCCEEDED(properties->GetValue(key, &value)) && value.vt == VT_LPWSTR && value.pwszVal) {
        result = utf_utils::to_utf8(value.pwszVal);
      }
      PropVariantClear(&value);
      return result;
    }

    /**
     * @brief Windows of Store applications that `EnumWindows` leaves out, as it does while they fill the screen.
     */
    std::vector<HWND> unlisted_windows(const std::vector<HWND> &listed) {
      std::vector<HWND> result;
      const auto add = [&](HWND window) {
        if (window && std::ranges::find(listed, window) == listed.end() && std::ranges::find(result, window) == result.end()) {
          result.push_back(window);
        }
      };
      add(GetForegroundWindow());
      HWND window = nullptr;
      // The order can change meanwhile, so this could go round in circles.
      for (int i = 0; i < 1000 && (window = FindWindowExW(nullptr, window, L"ApplicationFrameWindow", nullptr)); ++i) {
        add(window);
      }
      return result;
    }

    std::vector<DWORD> process_ids() {
      std::vector<DWORD> ids(4096);
      DWORD bytes = 0;
      if (!EnumProcesses(ids.data(), static_cast<DWORD>(ids.size() * sizeof(DWORD)), &bytes)) {
        return {};
      }
      ids.resize(bytes / sizeof(DWORD));
      std::erase(ids, 0);
      return ids;
    }

    class watcher_t {
    public:
      explicit watcher_t(target_t target):
          target_(std::move(target)),
          start_(policy::clock::now()),
          reveal_(start_, target_.any_window ? policy::minimum_window_coverage : policy::fullscreen_coverage),
          thread_([this](const std::stop_token stop) {
            try {
              run(stop);
            } catch (const std::exception &e) {
              BOOST_LOG(warning) << "Launch reveal: stopped watching: " << e.what();
              ::launch_splash::reveal(target_.launch, "watching failed");
            }
            g_watching = false;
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
        // A shortcut to a store or to Playnite only passes the launch on.
        if (const auto name = file_name(target_.shortcut_program); policy::can_be_application(name, policy::store_name(name, {}))) {
          shortcut_dir_ = target_.shortcut_program.substr(0, target_.shortcut_program.size() - name.size());
        }
        refresh_game();
        for (const auto &window : enumerate({})) {
          known_windows_.try_emplace(window.handle, sighting_t {start_, nullptr});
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
              g_game_pid = 0;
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
          log(std::format("no window of the application was found; in front: {} [class {}, application ID \"{}\"]", file_name(process(content_process(front, name)).exe), name, application_id(front)));
        }
        phase_ = phase_e::playing;
        g_watching = false;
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
        refresh_game();
        auto windows = enumerate({});
        // The splash may have gone before the application opened.
        if (!was_full_screen_ && now_ - start_ < policy::loading_timeout) {
          remember_windows(windows);
          if (adopt_unknown_window(windows)) {
            windows = enumerate({});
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
            g_game_window = nullptr;
          }
          return;
        }
        const auto *game = matches[*index];
        was_full_screen_ |= game->area.size() >= policy::fullscreen_coverage;
        if (g_game_window.load() == game->handle) {
          return;
        }
        DWORD owner = 0;
        GetWindowThreadProcessId(game->handle, &owner);
        game_process_.attach(OpenProcess(SYNCHRONIZE, FALSE, game->pid));
        g_game_window = nullptr;
        g_game_pid = owner;
        g_game_monitor = MonitorFromWindow(game->handle, MONITOR_DEFAULTTONEAREST);
        g_game_launch = target_.launch;
        g_game_window = game->handle;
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
        if (!adopted_exe_.empty() || adopted_frame_ || std::ranges::any_of(windows, [](const window_t &window) {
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
          adopted_frame_ = window.handle;
        } else {
          adopted_exe_ = window.process.exe;
        }
        processes_.clear();
        log(std::format("no window is known to belong to the application, so watching {} [class {}]", file_name(window.process.exe), window.window_class));
        return true;
      }

      // Anything but the desktop, a launcher or an overlay.
      bool application_may_be_in_front() {
        const auto front = GetForegroundWindow();
        const auto &[exe, package, matched_by] = process(content_process(front, window_class(front)));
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
        closing_ = policy::closing_t(now_);
        reveal_ = policy::reveal_t(now_, policy::fullscreen_coverage);
        frames_ = policy::history_t<std::shared_ptr<const frame_t>>(frame_history);
        baseline_.reset();
        game_window_ = {};
        game_first_seen_.reset();
        submit_frame(nullptr);
        known_windows_.clear();
        for (const auto &window : enumerate(display_)) {
          known_windows_.try_emplace(window.handle, sighting_t {now_, nullptr});
        }
        g_watching = true;
      }

      /**
       * @return Whether the screen is shown again.
       */
      bool poll_closing() {
        if (platf::dxgi::is_secure_desktop_active()) {
          return finish("Windows is showing a secure screen");
        }
        take_frame();
        refresh_game();
        const auto frame = frames_.empty() ? nullptr : frames_.newest();
        const auto windows = enumerate(frame ? std::optional(frame->display) : display_);
        remember_windows(windows);
        const auto observation = observe(windows, frame);

        policy::closing_t::observation_t closing;
        closing.now = now_;
        closing.running = game_process_ && WaitForSingleObject(game_process_.get(), 0) == WAIT_TIMEOUT;
        closing.full_screen_window = observation.window_present && observation.coverage >= policy::fullscreen_coverage;
        DWORD owner = 0;
        GetWindowThreadProcessId(game_window_, &owner);
        closing.reopened = closing.full_screen_window && !observation.frozen && observation.covered <= policy::maximum_covered && owner == g_game_pid;
        closing.other_window = std::ranges::any_of(windows, [](const window_t &window) {
          if (_stricmp(file_name(window.process.exe).c_str(), "WerFault.exe") == 0) {
            return true;
          }
          return !window.process.matched_by.empty() && window.area.size() < policy::fullscreen_coverage && (is_message_box(window) || window.area.size() >= policy::minimum_window_coverage);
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
        refresh_game();

        const auto frame = frames_.empty() ? nullptr : frames_.newest();
        const auto display = frame ? std::optional(frame->display) : std::nullopt;
        auto windows = enumerate(display);
        remember_windows(windows);
        if (adopt_unknown_window(windows)) {
          windows = enumerate(display);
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
          quietness_.update(now_, read_usage());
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

      std::map<std::uint32_t, policy::usage_t> read_usage() {
        std::map<std::uint32_t, policy::usage_t> result;
        for (const auto pid : process_ids()) {
          if (!process(pid).matched_by.empty()) {
            if (const auto usage = launch_reveal::read_usage(pid)) {
              result.emplace(pid, *usage);
            }
          }
        }
        return result;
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
          baseline_ = sighting.before;
        }
        if (game->handle != game_window_) {
          game_window_ = game->handle;
          game_window_since_ = sighting.time;
          log(std::format("application window: {} [class {}], matched by {}", file_name(game->process.exe), game->window_class, game->process.matched_by));
        }

        result.window_present = true;
        result.window = reinterpret_cast<std::uintptr_t>(game->handle);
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
        if (frame && frame->time >= game_window_since_ - poll_interval && (baseline_ || now_ - *game_first_seen_ >= unknown_baseline_delay)) {
          result.detail = policy::detail_share(frame->cells, game->area);
          if (baseline_) {
            result.changed = policy::changed_share(baseline_->cells, frame->cells, game->area);
            result.baseline_blank = policy::detail_share(baseline_->cells, game->area) < policy::minimum_detail;
          }
        }
        result.baseline_missing = !baseline_ || (frame && (baseline_->cells.width != frame->cells.width || baseline_->cells.height != frame->cells.height));
        return result;
      }

      void take_frame() {
        std::shared_ptr<const frame_t> frame;
        {
          std::lock_guard lock(g_frame_mutex);
          frame = g_frame;
        }
        if (!frame || frame->time < start_ || (!frames_.empty() && frames_.newest() == frame)) {
          return;
        }
        frames_.push(frame->time, frame);
      }

      void refresh_game() {
        std::string install_dir = target_.install_dir;
        std::string exe;
        if (!target_.playnite_id.empty()) {
          for (const auto &game : platf::playnite::get_active_game_statuses()) {
            if (game.active && _stricmp(game.id.c_str(), target_.playnite_id.c_str()) == 0) {
              install_dir = game.install_dir;
              exe = game.exe;
            }
          }
          if (install_dir.empty()) {
            platf::playnite::get_cached_install_dir(target_.playnite_id, install_dir);
          }
        }
        if (install_dir == install_dir_ && exe == exe_) {
          return;
        }
        install_dir_ = install_dir;
        exe_ = exe;
        processes_.clear();
        const std::filesystem::path path(utf_utils::from_utf8(install_dir));
        // A bare drive would match every program on it.
        usable_dir_ = path.has_relative_path() ? install_dir : std::string {};
        resolved_dir_ = usable_dir_.empty() ? std::string {} : resolved_directory(install_dir);
        package_name_ = usable_dir_.empty() ? std::string {} : read_package_name(path);
        if (package_name_.empty() && path.parent_path().filename() == L"WindowsApps") {
          // These folders are called Name_Version_Architecture_Resource_Publisher.
          const auto folder = utf_utils::to_utf8(path.filename().wstring());
          package_name_ = folder.substr(0, folder.find('_'));
        }
      }

      process_t identify(const DWORD pid) {
        process_t result;
        std::wstring path;
        playnite_launcher::focus::get_process_image_path(pid, path);
        result.exe = utf_utils::to_utf8(path);
        if (winrt::handle process {OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)}) {
          std::array<wchar_t, package_name_length> name {};
          auto length = static_cast<UINT32>(name.size());
          if (GetPackageFullName(process.get(), &length, name.data()) == ERROR_SUCCESS) {
            result.package = utf_utils::to_utf8(name.data());
          }
        }

        // Names only: an "exe" can also be a launcher link such as steam:// or shell:.
        const auto expected = file_name(exe_);
        if (foreground_app::path_is_under_directory(result.exe, usable_dir_)) {
          result.matched_by = "install folder";
        } else if (!resolved_dir_.empty() && foreground_app::path_is_under_directory(resolved_directory(result.exe), resolved_dir_)) {
          result.matched_by = "resolved install folder";
        } else if (policy::package_has_name(result.package, package_name_)) {
          result.matched_by = "Store package";
        } else if (expected.size() > 4 && _stricmp(expected.c_str() + expected.size() - 4, ".exe") == 0 && foreground_app::path_equal_or_basename_match(expected, result.exe)) {
          result.matched_by = "program name";
        } else if (target_.playnite_id.empty() && target_.install_dir.empty() && proc::proc.running_app_contains_pid(pid)) {
          result.matched_by = "launched process";
        } else if (foreground_app::path_is_under_directory(result.exe, shortcut_dir_)) {
          result.matched_by = "folder of the Steam shortcut";
        } else if (!adopted_exe_.empty() && _stricmp(adopted_exe_.c_str(), result.exe.c_str()) == 0) {
          result.matched_by = "new full-screen window";
        }
        return result;
      }

      /**
       * @brief Recognise the application's frame window when the application is not inside it.
       */
      void identify_frame(window_t &window) {
        if (window.handle != adopted_frame_ && !policy::package_has_name(application_id(window.handle), package_name_)) {
          return;
        }
        // The frame outlives the application, so the process is needed too.
        for (const auto pid : process_ids()) {
          if (const auto &candidate = process(pid); !candidate.matched_by.empty()) {
            window.pid = pid;
            window.process = candidate;
            break;
          }
        }
        window.process.matched_by = window.handle == adopted_frame_ ? "new full-screen window" : "application ID of the window";
      }

      /**
       * @return Nothing when the window is not on the display.
       */
      std::optional<window_t> inspect(HWND handle, const std::optional<RECT> &streamed_display) {
        DWORD cloaked = 0;
        RECT rect {};
        if (!IsWindowVisible(handle) || IsIconic(handle) || handle == GetShellWindow() ||
            (SUCCEEDED(DwmGetWindowAttribute(handle, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) ||
            (FAILED(DwmGetWindowAttribute(handle, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))) && !GetWindowRect(handle, &rect))) {
          return std::nullopt;
        }
        RECT display {};
        if (streamed_display) {
          display = *streamed_display;
        } else {
          // No picture yet, so the streamed display is unknown.
          MONITORINFO monitor {};
          monitor.cbSize = sizeof(monitor);
          if (!GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), &monitor)) {
            return std::nullopt;
          }
          display = monitor.rcMonitor;
        }
        const double width = display.right - display.left;
        const double height = display.bottom - display.top;
        if (width <= 0 || height <= 0) {
          return std::nullopt;
        }
        window_t window;
        window.handle = handle;
        window.area = policy::intersect({(rect.left - display.left) / width, (rect.top - display.top) / height, (rect.right - display.left) / width, (rect.bottom - display.top) / height}, {});
        if (window.area.size() <= 0) {
          return std::nullopt;
        }
        window.window_class = window_class(handle);
        window.pid = content_process(handle, window.window_class);
        const auto style = GetWindowLongPtrW(handle, GWL_EXSTYLE);
        // "Ghost" is the stand-in that Windows shows over a frozen window.
        window.passive = (style & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) != 0 || window.window_class == "Progman" || window.window_class == "WorkerW" || window.window_class == "Ghost";
        window.process = process(window.pid);
        if (window.window_class == store_frame_class && window.process.matched_by.empty()) {
          identify_frame(window);
        }
        return window;
      }

      /**
       * @return The windows on the display, front to back.
       */
      std::vector<window_t> enumerate(const std::optional<RECT> &display) {
        std::vector<HWND> handles;
        EnumWindows([](HWND handle, LPARAM param) -> BOOL {
          reinterpret_cast<std::vector<HWND> *>(param)->push_back(handle);
          return TRUE;
        },
                    reinterpret_cast<LPARAM>(&handles));
        std::vector<window_t> windows;
        for (const auto handle : unlisted_windows(handles)) {
          auto window = inspect(handle, display);
          // Windows keeps some of its own there, and they cover nothing.
          if (window && (!window->process.matched_by.empty() || (handle == GetForegroundWindow() && (window->window_class == store_frame_class || !is_part_of_windows(window->process.exe))))) {
            windows.push_back(std::move(*window));
          }
        }
        for (const auto handle : handles) {
          if (auto window = inspect(handle, display)) {
            windows.push_back(std::move(*window));
          }
        }
        return windows;
      }

      // Process details are cached briefly: a process id can be reused, and a launched
      // process can join the tracked group after its window exists.
      const process_t &process(const DWORD pid) {
        auto &[time, value] = processes_[pid];
        if (time == policy::clock::time_point {} || policy::clock::now() - time > (phase_ == phase_e::playing ? 30s : 2s)) {
          value = identify(pid);
          time = policy::clock::now();
        }
        return value;
      }

      void log(const std::string &text) const {
        BOOST_LOG(info) << "Launch reveal: +" << std::format("{:.1f}s ", std::chrono::duration<double>(now_ - start_).count()) << text;
      }

      target_t target_;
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
      std::string install_dir_;
      std::string shortcut_dir_;
      std::string exe_;
      std::string adopted_exe_;
      HWND adopted_frame_ {};
      std::string usable_dir_;
      std::string resolved_dir_;
      std::string package_name_;
      std::map<DWORD, std::pair<policy::clock::time_point, process_t>> processes_;
      std::map<HWND, sighting_t> known_windows_;

      HWND game_window_ {};
      policy::clock::time_point game_window_since_ {};
      std::optional<policy::clock::time_point> game_first_seen_;
      policy::history_t<std::shared_ptr<const frame_t>> frames_ {frame_history};
      std::shared_ptr<const frame_t> baseline_;

      // Last member: it uses all of the above.
      std::jthread thread_;
    };

    /**
     * @brief Another full-screen window of the same program, if it is on top now.
     *
     * Some games show every intro video in a window of its own, above their main window.
     */
    HWND next_game_window(const DWORD pid, const HMONITOR display) {
      struct search_t {
        DWORD pid;
        HMONITOR display;
        RECT area;
        HWND found;
      };

      MONITORINFO monitor {};
      monitor.cbSize = sizeof(monitor);
      if (!pid || !display || !GetMonitorInfoW(display, &monitor)) {
        return nullptr;
      }
      search_t search {pid, display, monitor.rcMonitor, nullptr};
      // From top to bottom.
      EnumWindows([](HWND window, LPARAM context) -> BOOL {
        auto &search = *reinterpret_cast<search_t *>(context);
        DWORD cloaked = 0;
        RECT rect {};
        if (!IsWindowVisible(window) || IsIconic(window) || (GetWindowLongPtrW(window, GWL_EXSTYLE) & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) != 0 ||
            (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) ||
            !GetWindowRect(window, &rect)) {
          return TRUE;
        }
        const double width = search.area.right - search.area.left;
        const double height = search.area.bottom - search.area.top;
        const auto covered = policy::intersect({(rect.left - search.area.left) / width, (rect.top - search.area.top) / height, (rect.right - search.area.left) / width, (rect.bottom - search.area.top) / height}, {}).size();
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        // Every Store application has its frame from the same program.
        if (pid == search.pid && window_class(window) != store_frame_class) {
          if (covered < policy::fullscreen_coverage) {
            return TRUE;
          }
          search.found = window;
          return FALSE;
        }
        return covered <= policy::maximum_covered;
      }, reinterpret_cast<LPARAM>(&search));
      return search.found;
    }

    std::mutex g_watcher_mutex;
    std::unique_ptr<watcher_t> g_watcher;
  }  // namespace

  void begin(target_t target) {
    std::lock_guard lock(g_watcher_mutex);
    g_watcher.reset();
    g_game_window = nullptr;
    {
      std::lock_guard frame_lock(g_frame_mutex);
      g_frame.reset();
    }
    const auto launch = target.launch;
    g_watching = true;
    try {
      g_watcher = std::make_unique<watcher_t>(std::move(target));
    } catch (const std::exception &e) {
      g_watching = false;
      BOOST_LOG(warning) << "Launch reveal: could not start watching: " << e.what();
      ::launch_splash::reveal(launch, "watching failed");
    }
  }

  void end() {
    std::lock_guard lock(g_watcher_mutex);
    g_watcher.reset();
    if (g_game_window.exchange(nullptr) && ::launch_splash::cover(g_game_launch)) {
      BOOST_LOG(info) << "Launch reveal: hiding the screen: the application is being closed";
    }
  }

  bool cover_if_closed() {
    auto window = g_game_window.load();
    if (!window) {
      return false;
    }
    const auto start = policy::clock::now();
    DWORD pid = 0;
    // The handle of a closed window can come back for another program.
    const bool open = GetWindowThreadProcessId(window, &pid) != 0 && pid == g_game_pid.load() && IsWindowVisible(window);
    const auto spent = g_check_nanoseconds += std::chrono::nanoseconds(policy::clock::now() - start).count();
    const auto checks = ++g_checks;
    if (open) {
      return false;
    }
    const auto next = next_game_window(g_game_pid, g_game_monitor);
    if (!g_game_window.compare_exchange_strong(window, next)) {
      return false;
    }
    if (next) {
      BOOST_LOG(info) << "Launch reveal: the application's window closed, but another one fills the screen";
      return false;
    }
    const bool covered = ::launch_splash::cover(g_game_launch);
    BOOST_LOG(info) << "Launch reveal: " << (covered ? "hiding the screen: " : "") << "the application's window closed ("
                    << checks << " checks, " << spent / static_cast<std::int64_t>(checks) << " ns each)";
    return covered;
  }

  bool frame_tap_t::prepare(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &frame) {
    if (mips_ && source_width_ == frame.Width && source_height_ == frame.Height && format_ == frame.Format) {
      return true;
    }
    mips_ = nullptr;
    mips_view_ = nullptr;
    readback_ = nullptr;
    source_width_ = frame.Width;
    source_height_ = frame.Height;
    format_ = frame.Format;
    level_ = 0;
    while ((frame.Width >> (level_ + 1)) >= minimum_picture_width && (frame.Height >> (level_ + 1)) > 0) {
      ++level_;
    }

    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = frame.Width;
    desc.Height = frame.Height;
    desc.MipLevels = level_ + 1;
    desc.ArraySize = 1;
    desc.Format = frame.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, mips_.put())) ||
        FAILED(device->CreateShaderResourceView(mips_.get(), nullptr, mips_view_.put()))) {
      return false;
    }
    desc.Width = std::max(frame.Width >> level_, 1u);
    desc.Height = std::max(frame.Height >> level_, 1u);
    desc.MipLevels = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, readback_.put()));
  }

  void frame_tap_t::copy(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *frame) {
    copied_ = false;
    if (failed_ || !g_watching.load(std::memory_order_relaxed) || !device || !context || !frame) {
      return;
    }
    D3D11_TEXTURE2D_DESC desc {};
    frame->GetDesc(&desc);
    if (!prepare(device, desc)) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch reveal: cannot copy captured pictures in format " << desc.Format;
      return;
    }
    context->CopySubresourceRegion(mips_.get(), 0, 0, 0, 0, frame, 0, nullptr);
    copy_time_ = policy::clock::now();
    copied_ = true;
  }

  void frame_tap_t::publish(ID3D11DeviceContext *context, const RECT &display_rect, const int turns) {
    const auto now = policy::clock::now();
    if (!copied_ || now - last_publish_ < frame_interval) {
      return;
    }
    copied_ = false;
    last_publish_ = now;
    if (level_ > 0) {
      context->GenerateMips(mips_view_.get());
    }
    context->CopySubresourceRegion(readback_.get(), 0, 0, 0, 0, mips_.get(), level_, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (FAILED(context->Map(readback_.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch reveal: cannot read captured pictures";
      return;
    }
    auto frame = std::make_shared<frame_t>();
    frame->time = copy_time_;
    frame->display = relative_to_main_display(display_rect);
    policy::picture_t picture;
    picture.width = static_cast<int>(std::max(source_width_ >> level_, 1u));
    picture.height = static_cast<int>(std::max(source_height_ >> level_, 1u));
    picture.rgb.resize(static_cast<std::size_t>(picture.width) * picture.height * 3);
    bool supported = true;
    auto *rgb = picture.rgb.data();
    for (int y = 0; supported && y < picture.height; ++y) {
      const auto *row = static_cast<const std::uint8_t *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
      for (int x = 0; supported && x < picture.width; ++x, rgb += 3) {
        supported = read_pixel(row, static_cast<UINT>(x), format_, rgb);
      }
    }
    context->Unmap(readback_.get(), 0);
    if (!supported) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch reveal: unsupported captured picture format " << format_;
      return;
    }
    frame->cells = policy::shrink(policy::upright(std::move(picture), turns), detection_width);
    submit_frame(std::move(frame));
  }

  bool picture_tap_t::publish(const std::uint8_t *bgra, const int width, const int height, const policy::clock::time_point time, const RECT &display_rect) {
    if (!g_watching.load(std::memory_order_relaxed)) {
      return true;
    }
    const auto now = policy::clock::now();
    if (now - last_publish_ < frame_interval) {
      return false;
    }
    last_publish_ = now;
    policy::picture_t picture;
    picture.width = width;
    picture.height = height;
    picture.rgb.resize(static_cast<std::size_t>(width) * height * 3);
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
      picture.rgb[i * 3] = bgra[i * 4 + 2];
      picture.rgb[i * 3 + 1] = bgra[i * 4 + 1];
      picture.rgb[i * 3 + 2] = bgra[i * 4];
    }
    auto frame = std::make_shared<frame_t>();
    frame->time = time;
    frame->display = relative_to_main_display(display_rect);
    frame->cells = policy::shrink(picture, detection_width);
    submit_frame(std::move(frame));
    return true;
  }
}  // namespace platf::launch_reveal
