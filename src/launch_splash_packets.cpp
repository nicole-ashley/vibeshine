/**
 * @file src/launch_splash_packets.cpp
 * @brief Applies the launch splash's input filter to the clients' input packets.
 */
#include <cstdint>
extern "C" {
#include <moonlight-common-c/src/Input.h>
#include <moonlight-common-c/src/Limelight.h>
}

#include "launch_splash.h"
#include "launch_splash_packets.h"
#include "utility.h"

#include <limits>

namespace launch_splash {
  bool pass_packet(input_filter_t &filter, PNV_INPUT_HEADER payload, const std::size_t controllers) {
    enum source_e : std::uint64_t {
      keyboard = std::uint64_t {1} << 40,
      mouse = std::uint64_t {2} << 40,
      touch = std::uint64_t {3} << 40,
      pen = std::uint64_t {4} << 40,
      touchpad = std::uint64_t {5} << 40,
    };

    const bool held = holds_input();
    // `source` leaves room for the 32 bits of the pointer.
    const auto contact = [&](const std::uint64_t source, const std::uint32_t pointer, const std::uint8_t event) -> input_filter_t::verdict_t {
      const auto id = source | pointer;
      switch (event) {
        case LI_TOUCH_EVENT_DOWN:
          return filter.press(id, true, held);
        case LI_TOUCH_EVENT_UP:
        case LI_TOUCH_EVENT_CANCEL:
          return filter.press(id, false, held);
        case LI_TOUCH_EVENT_MOVE:
          return {!filter.swallowed(id), false};
        case LI_TOUCH_EVENT_HOVER:
          return filter.momentary(held);
        case LI_TOUCH_EVENT_CANCEL_ALL:
          filter.cancel(source, source | std::numeric_limits<std::uint32_t>::max());
          return {};
        default:
          return {};
      }
    };

    input_filter_t::verdict_t verdict;
    switch (util::endian::little(payload->magic)) {
      case MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5:
      case MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5:
        verdict = filter.press(mouse | ((PNV_MOUSE_BUTTON_PACKET) payload)->button, util::endian::little(payload->magic) == MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5, held);
        break;
      case KEY_DOWN_EVENT_MAGIC:
      case KEY_UP_EVENT_MAGIC:
        {
          const auto key = static_cast<std::uint8_t>(((PNV_KEYBOARD_PACKET) payload)->keyCode & 0xFF);
          verdict = filter.press(keyboard | key, util::endian::little(payload->magic) == KEY_DOWN_EVENT_MAGIC, held);
          // Shift, Ctrl, Alt and Windows are often held for the client's own shortcuts.
          const bool modifier = (key >= 0x10 && key <= 0x12) || key == 0x5B || key == 0x5C || (key >= 0xA0 && key <= 0xA5);
          verdict.pressed = verdict.pressed && !modifier;
          break;
        }
      case SCROLL_MAGIC_GEN5:
      case SS_HSCROLL_MAGIC:
      case UTF8_TEXT_EVENT_MAGIC:
        verdict = filter.momentary(held);
        break;
      case SS_TOUCH_MAGIC:
        {
          const auto *packet = (PSS_TOUCH_PACKET) payload;
          verdict = contact(touch, util::endian::little(packet->pointerId), packet->eventType);
          break;
        }
      case SS_PEN_MAGIC:
        verdict = contact(pen, 0, ((PSS_PEN_PACKET) payload)->eventType);
        break;
      case SS_CONTROLLER_TOUCH_MAGIC:
        {
          const auto *packet = (PSS_CONTROLLER_TOUCH_PACKET) payload;
          verdict = contact(touchpad | (static_cast<std::uint64_t>(packet->controllerNumber) << 32), util::endian::little(packet->pointerId), packet->eventType);
          // Fingers rest on touchpads, so only a click of the pad counts as a press.
          verdict.pressed = false;
          break;
        }
      case MULTI_CONTROLLER_MAGIC_GEN5:
        {
          auto *packet = (PNV_MULTI_CONTROLLER_PACKET) payload;
          if (packet->controllerNumber < 0 || packet->controllerNumber >= controllers) {
            break;
          }
          const auto buttons = static_cast<std::uint32_t>(static_cast<std::uint16_t>(packet->buttonFlags)) |
                               (static_cast<std::uint32_t>(static_cast<std::uint16_t>(packet->buttonFlags2)) << 16);
          const auto pad = filter.controller(static_cast<std::uint16_t>(packet->controllerNumber), buttons, packet->leftTrigger, packet->rightTrigger, held);
          packet->buttonFlags = static_cast<short>(pad.buttons & 0xFFFF);
          packet->buttonFlags2 = static_cast<short>(pad.buttons >> 16);
          packet->leftTrigger = pad.left_trigger;
          packet->rightTrigger = pad.right_trigger;
          if (!pad.sticks) {
            packet->leftStickX = packet->leftStickY = packet->rightStickX = packet->rightStickY = 0;
          }
          verdict.pressed = pad.pressed;
          break;
        }
      default:
        break;
    }
    if (verdict.pressed) {
      press();
    }
    return verdict.forward;
  }
}  // namespace launch_splash
