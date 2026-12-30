#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace dream::core {

// A float as an IEEE half, rounded to nearest, saturating at the largest finite value.
[[nodiscard]] inline std::uint16_t to_half(float value) noexcept {
    value = std::clamp(value, -65504.0f, 65504.0f);
    const auto bits = std::bit_cast<std::uint32_t>(value);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xffu) - 127 + 15;
    std::uint32_t mantissa = bits & 0x7fffffu;
    if (exponent <= 0) {
        if (exponent < -10) {
            return static_cast<std::uint16_t>(sign);
        }
        mantissa = (mantissa | 0x800000u) >> (1 - exponent);
        return static_cast<std::uint16_t>(sign | ((mantissa + 0x1000u) >> 13));
    }
    std::uint32_t half = sign | (static_cast<std::uint32_t>(exponent) << 10) | (mantissa >> 13);
    // Round to nearest, which may carry into the exponent, as it should.
    if ((mantissa & 0x1fffu) > 0x1000u || ((mantissa & 0x1fffu) == 0x1000u && (half & 1u))) {
        ++half;
    }
    return static_cast<std::uint16_t>(std::min<std::uint32_t>(half, sign | 0x7bffu));
}

// The float that a finite half stands for.
[[nodiscard]] inline float from_half(std::uint16_t half) noexcept {
    const float sign = (half & 0x8000u) != 0 ? -1.0f : 1.0f;
    const int exponent = (half >> 10) & 0x1f;
    const auto mantissa = static_cast<float>(half & 0x3ffu);
    if (exponent == 0) {
        return sign * std::ldexp(mantissa, -24);
    }
    return sign * std::ldexp(1024.0f + mantissa, exponent - 25);
}

} // namespace dream::core
