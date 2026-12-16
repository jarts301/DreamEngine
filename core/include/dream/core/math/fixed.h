#pragma once

#include <compare>
#include <cstdint>
#include <limits>

namespace dream::core {

// A number with 16 bits after the binary point, in 32 bits: from about -32768 to 32767, in steps of
// 1/65536. Its arithmetic is integer arithmetic, so every machine gets the same result from the
// same numbers, which floats don't promise across compilers and processors. Games that roll back
// (ADR 0120) keep their state in it.
//
// Results that don't fit wrap, as unsigned integers do; division rounds toward zero, and division
// by zero gives the largest or smallest value. Converting from a float is exact only for numbers
// it can hold; use it for constants and settings, not for what the simulation computes.
class Fixed {
public:
    static constexpr int k_fraction_bits = 16;
    static constexpr std::int32_t k_one = std::int32_t{1} << k_fraction_bits;

    constexpr Fixed() = default;

    [[nodiscard]] static constexpr Fixed from_raw(std::int32_t raw) {
        Fixed value;
        value.m_raw = raw;
        return value;
    }
    [[nodiscard]] static constexpr Fixed from_int(std::int32_t value) {
        return from_raw(static_cast<std::int32_t>(static_cast<std::uint32_t>(value)
                                                  << k_fraction_bits));
    }
    // numerator / denominator, rounded toward zero: Fixed::ratio(3, 2) is 1.5.
    [[nodiscard]] static constexpr Fixed ratio(std::int32_t numerator, std::int32_t denominator) {
        return from_int(numerator) / from_int(denominator);
    }
    // Rounded to the nearest step.
    [[nodiscard]] static constexpr Fixed from_float(double value) {
        const double scaled = value * static_cast<double>(k_one);
        return from_raw(static_cast<std::int32_t>(scaled < 0.0 ? scaled - 0.5 : scaled + 0.5));
    }

    [[nodiscard]] constexpr std::int32_t raw() const {
        return m_raw;
    }
    // Rounded toward negative infinity.
    [[nodiscard]] constexpr std::int32_t floor() const {
        return m_raw >> k_fraction_bits;
    }
    [[nodiscard]] constexpr float to_float() const {
        return static_cast<float>(m_raw) / static_cast<float>(k_one);
    }
    [[nodiscard]] constexpr double to_double() const {
        return static_cast<double>(m_raw) / static_cast<double>(k_one);
    }

    constexpr auto operator<=>(const Fixed&) const = default;

    [[nodiscard]] constexpr Fixed operator-() const {
        return from_raw(wrap(-static_cast<std::int64_t>(m_raw)));
    }
    [[nodiscard]] friend constexpr Fixed operator+(Fixed a, Fixed b) {
        return from_raw(wrap(static_cast<std::int64_t>(a.m_raw) + b.m_raw));
    }
    [[nodiscard]] friend constexpr Fixed operator-(Fixed a, Fixed b) {
        return from_raw(wrap(static_cast<std::int64_t>(a.m_raw) - b.m_raw));
    }
    [[nodiscard]] friend constexpr Fixed operator*(Fixed a, Fixed b) {
        // Arithmetic shifts of negative numbers are defined since C++20.
        return from_raw(wrap((static_cast<std::int64_t>(a.m_raw) * b.m_raw) >> k_fraction_bits));
    }
    [[nodiscard]] friend constexpr Fixed operator/(Fixed a, Fixed b) {
        if (b.m_raw == 0) {
            return from_raw(a.m_raw < 0 ? std::numeric_limits<std::int32_t>::min()
                                        : std::numeric_limits<std::int32_t>::max());
        }
        return from_raw(
            wrap((static_cast<std::int64_t>(a.m_raw) * k_one) / static_cast<std::int64_t>(b.m_raw)));
    }
    [[nodiscard]] friend constexpr Fixed operator*(Fixed a, std::int32_t b) {
        return from_raw(wrap(static_cast<std::int64_t>(a.m_raw) * b));
    }
    [[nodiscard]] friend constexpr Fixed operator/(Fixed a, std::int32_t b) {
        return a / from_int(b);
    }

    constexpr Fixed& operator+=(Fixed b) {
        return *this = *this + b;
    }
    constexpr Fixed& operator-=(Fixed b) {
        return *this = *this - b;
    }
    constexpr Fixed& operator*=(Fixed b) {
        return *this = *this * b;
    }
    constexpr Fixed& operator/=(Fixed b) {
        return *this = *this / b;
    }

private:
    [[nodiscard]] static constexpr std::int32_t wrap(std::int64_t value) {
        return static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::uint64_t>(value)));
    }

    std::int32_t m_raw = 0;
};

[[nodiscard]] constexpr Fixed abs(Fixed value) {
    return value < Fixed{} ? -value : value;
}

[[nodiscard]] constexpr Fixed min(Fixed a, Fixed b) {
    return b < a ? b : a;
}

[[nodiscard]] constexpr Fixed max(Fixed a, Fixed b) {
    return a < b ? b : a;
}

[[nodiscard]] constexpr Fixed clamp(Fixed value, Fixed least, Fixed most) {
    return max(least, min(value, most));
}

// The square root, rounded down to a step; 0 for negative numbers.
[[nodiscard]] constexpr Fixed sqrt(Fixed value) {
    if (value.raw() <= 0) {
        return Fixed{};
    }
    // sqrt(raw / 2^16) * 2^16 = sqrt(raw * 2^16), an integer square root of a 48-bit number.
    std::uint64_t remainder = static_cast<std::uint64_t>(value.raw()) << Fixed::k_fraction_bits;
    std::uint64_t root = 0;
    std::uint64_t bit = std::uint64_t{1} << 62;
    while (bit > remainder) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (remainder >= root + bit) {
            remainder -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return Fixed::from_raw(static_cast<std::int32_t>(root));
}

// Two Fixed numbers, for positions and velocities in a 2D game that rolls back.
struct FixedVec2 {
    Fixed x;
    Fixed y;

    constexpr bool operator==(const FixedVec2&) const = default;

    [[nodiscard]] friend constexpr FixedVec2 operator+(FixedVec2 a, FixedVec2 b) {
        return {a.x + b.x, a.y + b.y};
    }
    [[nodiscard]] friend constexpr FixedVec2 operator-(FixedVec2 a, FixedVec2 b) {
        return {a.x - b.x, a.y - b.y};
    }
    [[nodiscard]] friend constexpr FixedVec2 operator*(FixedVec2 a, Fixed b) {
        return {a.x * b, a.y * b};
    }
    constexpr FixedVec2& operator+=(FixedVec2 b) {
        return *this = *this + b;
    }
    constexpr FixedVec2& operator-=(FixedVec2 b) {
        return *this = *this - b;
    }
};

// A random number generator that every machine runs alike, to keep in a game's state that rolls
// back: xorshift32. Seed `state` with any number but 0, and save and load it with the rest.
struct DeterministicRandom {
    std::uint32_t state = 0x9e3779b9u;

    constexpr std::uint32_t next() {
        std::uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return x;
    }
    // From 0 to bound - 1; 0 when bound is 0.
    constexpr std::uint32_t below(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(
                                    (static_cast<std::uint64_t>(next()) * bound) >> 32);
    }
};

} // namespace dream::core
