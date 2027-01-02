/**
 * @file src/platform/windows/launch_splash_start.h
 * @brief Chooses the artwork for an application's launch splash and shows it.
 */
#pragma once

#include "launch_reveal.h"

#include <cstdint>

namespace proc {
  struct ctx_t;
}

namespace platf::launch_splash_start {
  /**
   * @param width Width that the display will probably have, or zero.
   * @param height Height that the display will probably have, or zero.
   * @return What to watch for. Without a splash, it has no launch.
   */
  launch_reveal::target_t show(const proc::ctx_t &app, std::int64_t width, std::int64_t height);
}  // namespace platf::launch_splash_start
