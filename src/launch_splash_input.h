/**
 * @file src/launch_splash_input.h
 * @brief Keeps a client's presses away from the host while a launch splash hides the screen.
 *
 * A press that starts under the splash is swallowed until it is released, even when the
 * splash goes away in between, so the host never sees half of it. A press that the host
 * already knows about is still released normally.
 */
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <set>

namespace launch_splash {
  class input_filter_t {
  public:
    struct verdict_t {
      bool forward {true};
      bool pressed {false};  // A new press that should clear the splash.
    };

    struct pad_t {
      std::uint32_t buttons {0};
      std::uint8_t left_trigger {0};
      std::uint8_t right_trigger {0};
      bool sticks {true};  // Whether the stick positions may be forwarded.
      bool pressed {false};
    };

    /**
     * @brief A key, mouse button, finger or pen that goes down or up.
     * @param id Unique among everything that this client can press.
     */
    verdict_t press(const std::uint64_t id, const bool down, const bool held) {
      if (!down) {
        return {swallowed_.erase(id) == 0, false};
      }
      if (swallowed_.contains(id)) {
        return {false, false};  // Key repeat or movement of a swallowed finger.
      }
      if (!held) {
        return {true, false};
      }
      swallowed_.insert(id);
      return {false, true};
    }

    [[nodiscard]] bool swallowed(const std::uint64_t id) const {
      return swallowed_.contains(id);
    }

    /**
     * @brief Everything with an ID from `first` to `last` was let go at once. The host should hear about it too.
     */
    void cancel(const std::uint64_t first, const std::uint64_t last) {
      swallowed_.erase(swallowed_.lower_bound(first), swallowed_.upper_bound(last));
    }

    /**
     * @brief Something without a release, such as scrolling or text.
     */
    static verdict_t momentary(const bool held) {
      return {!held, false};
    }

    /**
     * @brief The full state of one controller. Returns the state that may be forwarded.
     */
    pad_t controller(const std::uint16_t index, const std::uint32_t buttons, const std::uint8_t left_trigger, const std::uint8_t right_trigger, const bool held) {
      auto &pad = pads_[index];
      // Triggers join the buttons as two extra bits.
      std::uint64_t down = buttons;
      down |= left_trigger >= trigger_press ? left_bit : 0;
      down |= right_trigger >= trigger_press ? right_bit : 0;

      pad.swallowed &= down;
      pad_t result;
      if (held) {
        const auto fresh = down & ~pad.last;
        result.pressed = fresh != 0;
        // What the host already sees as held stays held; everything else is swallowed.
        pad.swallowed |= down & ~pad.forwarded;
        result.sticks = false;
      }
      pad.last = down;
      pad.forwarded = down & ~pad.swallowed;
      result.buttons = static_cast<std::uint32_t>(pad.forwarded & 0xFFFFFFFFu);
      result.left_trigger = held || (pad.swallowed & left_bit) ? 0 : left_trigger;
      result.right_trigger = held || (pad.swallowed & right_bit) ? 0 : right_trigger;
      return result;
    }

  private:
    static constexpr std::uint8_t trigger_press = 64;
    static constexpr std::uint64_t left_bit = std::uint64_t {1} << 32;
    static constexpr std::uint64_t right_bit = std::uint64_t {1} << 33;

    struct pad_state_t {
      std::uint64_t last {0};
      std::uint64_t forwarded {0};
      std::uint64_t swallowed {0};
    };

    std::set<std::uint64_t> swallowed_;
    std::map<std::uint16_t, pad_state_t> pads_;
  };
}  // namespace launch_splash
