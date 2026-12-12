#pragma once

#include "dream/core/math/matrix.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace dream::runtime {

// How a player sees colors (ADR 0103).
enum class ColorVision : std::uint8_t {
    Typical,
    // Reds look dark, and are confused with greens.
    Protanopia,
    // Greens are confused with reds. The most common.
    Deuteranopia,
    // Blues are confused with greens, and yellows with pinks. Rare.
    Tritanopia,
};

inline constexpr std::array<ColorVision, 4> k_color_visions{
    ColorVision::Typical, ColorVision::Protanopia, ColorVision::Deuteranopia,
    ColorVision::Tritanopia};

// "typical", "protanopia", "deuteranopia" or "tritanopia", as the player's preferences keep it.
[[nodiscard]] std::string_view to_string(ColorVision vision) noexcept;
[[nodiscard]] std::optional<ColorVision> parse_color_vision(std::string_view name) noexcept;

// A filter over everything a Renderer draws, for Renderer::set_color_filter.
struct ColorFilter {
    ColorVision vision = ColorVision::Typical;
    // How much of it, from 0, none, to 1, for players who don't see one of the colors at all.
    float strength = 1.0f;
    // Shows the frame as these players see it, for those making the game to check it, instead of
    // helping them tell its colors apart.
    bool simulate = false;

    bool operator==(const ColorFilter&) const = default;
};

// The filter as a matrix over linear colors, in its upper left 3x3. Nothing when it would change
// nothing. Greys, black and white stay as they are with every filter.
[[nodiscard]] std::optional<core::Mat4> color_filter_matrix(const ColorFilter& filter) noexcept;

} // namespace dream::runtime
