/**
 * @file src/launch_splash_packets.h
 * @brief Applies the launch splash's input filter to the clients' input packets.
 */
#pragma once

#include "launch_splash_input.h"

#include <cstddef>

extern "C" {
#include <moonlight-common-c/src/Input.h>
}

namespace launch_splash {
  /**
   * @brief Keep input from the host while a launch splash hides what it would do.
   *
   * May rewrite a controller packet.
   * @param controllers How many controllers the host supports.
   * @return Whether the packet may go on to the host.
   */
  bool pass_packet(input_filter_t &filter, PNV_INPUT_HEADER payload, std::size_t controllers);
}  // namespace launch_splash
