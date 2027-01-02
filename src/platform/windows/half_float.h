/**
 * @file src/platform/windows/half_float.h
 * @brief Conversion of the 16-bit floats in FP16 pictures.
 */
#pragma once

#include <cstdint>
#include <cstring>

namespace platf::dxgi {
  inline float half_to_float(std::uint16_t half) {
    const std::uint32_t sign = static_cast<std::uint32_t>(half & 0x8000u) << 16;
    int exponent = (half & 0x7C00u) >> 10;
    std::uint32_t mantissa = half & 0x03FFu;

    std::uint32_t bits = 0;
    if (exponent == 0) {
      if (mantissa == 0) {
        bits = sign;
      } else {
        while ((mantissa & 0x0400u) == 0) {
          mantissa <<= 1;
          --exponent;
        }
        ++exponent;
        mantissa &= ~0x0400u;
        bits = sign | (static_cast<std::uint32_t>(exponent + 127 - 15) << 23) | (mantissa << 13);
      }
    } else if (exponent == 31) {
      bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
      bits = sign | (static_cast<std::uint32_t>(exponent + 127 - 15) << 23) | (mantissa << 13);
    }

    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
  }
}  // namespace platf::dxgi
