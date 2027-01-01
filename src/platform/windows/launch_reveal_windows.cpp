/**
 * @file src/platform/windows/launch_reveal_windows.cpp
 * @brief The windows on the streamed display while an application is watched.
 */
#include "launch_reveal_windows.h"

#include "utf_utils.h"

#include <algorithm>
#include <array>
#include <dwmapi.h>
#include <propsys.h>
#include <shellapi.h>
#include <winrt/base.h>

namespace platf::launch_reveal {
  namespace {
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

    /**
     * @brief Recognise the application's frame window when the application is not inside it.
     */
    void identify_frame(processes_t &processes, window_t &window) {
      if (window.handle != processes.adopted_frame() && !policy::package_has_name(application_id(window.handle), processes.package_name())) {
        return;
      }
      // The frame outlives the application, so the process is needed too.
      if (const auto pid = processes.any_application_process()) {
        window.pid = pid;
        window.process = processes.process(pid);
      }
      window.process.matched_by = window.handle == processes.adopted_frame() ? "new full-screen window" : "application ID of the window";
    }

    /**
     * @return Nothing when the window is not on the display.
     */
    std::optional<window_t> inspect(processes_t &processes, HWND handle, const std::optional<RECT> &streamed_display) {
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
      window.process = processes.process(window.pid);
      if (window.window_class == store_frame_class && window.process.matched_by.empty()) {
        identify_frame(processes, window);
      }
      return window;
    }
  }  // namespace

  std::string window_class(HWND window) {
    std::array<wchar_t, 256> name {};
    const int length = GetClassNameW(window, name.data(), static_cast<int>(name.size()));
    return utf_utils::to_utf8(std::wstring(name.data(), static_cast<std::size_t>(std::max(length, 0))));
  }

  bool blocks_its_owner(HWND window) {
    const auto owner = GetWindow(window, GW_OWNER);
    return owner && !IsWindowEnabled(owner);
  }

  bool looks_like_message(HWND window) {
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    return (style & WS_CAPTION) == WS_CAPTION && (style & WS_SYSMENU) != 0 && (style & (WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) == 0;
  }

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

  bool is_system_error(const window_t &window) {
    if (!window.process.matched_by.empty()) {
      return false;
    }
    if (_stricmp(file_name(window.process.exe).c_str(), "WerFault.exe") == 0) {
      return true;
    }
    return window.window_class == "#32770" && is_part_of_windows(window.process.exe);
  }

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

  std::vector<window_t> enumerate_windows(processes_t &processes, const std::optional<RECT> &display) {
    std::vector<HWND> handles;
    EnumWindows([](HWND handle, LPARAM param) -> BOOL {
      reinterpret_cast<std::vector<HWND> *>(param)->push_back(handle);
      return TRUE;
    },
                reinterpret_cast<LPARAM>(&handles));
    std::vector<window_t> windows;
    for (const auto handle : unlisted_windows(handles)) {
      auto window = inspect(processes, handle, display);
      // Windows keeps some of its own there, and they cover nothing.
      if (window && (!window->process.matched_by.empty() || (handle == GetForegroundWindow() && (window->window_class == store_frame_class || !is_part_of_windows(window->process.exe))))) {
        windows.push_back(std::move(*window));
      }
    }
    for (const auto handle : handles) {
      if (auto window = inspect(processes, handle, display)) {
        windows.push_back(std::move(*window));
      }
    }
    return windows;
  }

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
}  // namespace platf::launch_reveal
