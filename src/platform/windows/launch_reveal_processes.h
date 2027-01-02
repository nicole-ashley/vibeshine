/**
 * @file src/platform/windows/launch_reveal_processes.h
 * @brief Tells which processes belong to the launched application.
 */
#pragma once

#include "launch_reveal.h"

#include <map>
#include <string>
#include <vector>

namespace platf::launch_reveal {
  struct process_t {
    std::string exe;
    std::string package;
    std::string matched_by;  // Empty when the process does not belong to the game.
  };

  std::string file_name(const std::string &path);
  bool is_part_of_windows(const std::string &exe);

  /**
   * @brief Not thread safe.
   */
  class processes_t {
  public:
    explicit processes_t(target_t target);

    /**
     * @brief Ask again where the application is installed. Playnite only says so once it starts.
     */
    void refresh_game();

    /**
     * @brief Count a program as the application, although nothing else says that it is.
     */
    void adopt_program(const std::string &exe);

    /**
     * @brief The same for a frame window, as all Store applications share one program for their frames.
     */
    void adopt_frame(HWND frame);

    [[nodiscard]] bool has_adopted() const {
      return !adopted_exe_.empty() || adopted_frame_;
    }

    [[nodiscard]] HWND adopted_frame() const {
      return adopted_frame_;
    }

    [[nodiscard]] const std::string &package_name() const {
      return package_name_;
    }

    /**
     * @brief Process details are cached briefly: a process id can be reused, and a launched
     * process can join the tracked group after its window exists.
     */
    const process_t &process(DWORD pid);

    void keep_for(const policy::clock::duration time) {
      kept_ = time;
    }

    /**
     * @brief The first process of the application, or 0.
     */
    DWORD any_application_process();

    /**
     * @brief What the application's processes have used so far.
     */
    std::map<std::uint32_t, policy::usage_t> read_usage();

  private:
    process_t identify(DWORD pid);

    /**
     * @brief Where a program really is. Remembered, as opening a file is slow and programs do not move while they run.
     */
    const std::string &resolved_exe(const std::string &exe);

    target_t target_;
    std::string install_dir_;
    std::string shortcut_dir_;
    std::string exe_;
    std::string adopted_exe_;
    HWND adopted_frame_ {};
    std::string usable_dir_;
    std::string resolved_dir_;
    std::string package_name_;
    policy::clock::duration kept_ {std::chrono::seconds {2}};
    std::map<std::string, std::string> resolved_exes_;
    std::map<DWORD, std::pair<policy::clock::time_point, process_t>> processes_;
  };
}  // namespace platf::launch_reveal
