#include "dream/runtime/color_filter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace dream::runtime {
namespace {

// By rows: what each of red, green and blue becomes.
using Rows = std::array<std::array<float, 3>, 3>;

constexpr Rows k_identity{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};

// How colors look without one kind of cone, over linear sRGB colors, from Machado, Oliveira and
// Fernandes, "A Physiologically-based Model for Simulation of Color Vision Deficiency" (2009), at
// their full severity.
constexpr Rows k_protanopia{{{0.152286f, 1.052583f, -0.204868f},
                             {0.114503f, 0.786281f, 0.099216f},
                             {-0.003882f, -0.048116f, 1.051998f}}};
constexpr Rows k_deuteranopia{{{0.367322f, 0.860646f, -0.227968f},
                               {0.280085f, 0.672501f, 0.047413f},
                               {-0.011820f, 0.042940f, 0.968881f}}};
constexpr Rows k_tritanopia{{{1.255528f, -0.076749f, -0.178779f},
                             {-0.078411f, 0.930809f, 0.147602f},
                             {0.004733f, 0.691367f, 0.303900f}}};

// Where the part of a color these players don't see goes, into those they do: what is lost of red
// into green and blue, or of blue into red and green.
constexpr Rows k_shift_red{{{0.0f, 0.0f, 0.0f}, {0.7f, 1.0f, 0.0f}, {0.7f, 0.0f, 1.0f}}};
constexpr Rows k_shift_blue{{{1.0f, 0.0f, 0.7f}, {0.0f, 1.0f, 0.7f}, {0.0f, 0.0f, 0.0f}}};

} // namespace

std::string_view to_string(ColorVision vision) noexcept {
    switch (vision) {
    case ColorVision::Typical:
        return "typical";
    case ColorVision::Protanopia:
        return "protanopia";
    case ColorVision::Deuteranopia:
        return "deuteranopia";
    case ColorVision::Tritanopia:
        return "tritanopia";
    }
    return "typical";
}

std::optional<ColorVision> parse_color_vision(std::string_view name) noexcept {
    for (const ColorVision vision : k_color_visions) {
        if (name == to_string(vision)) {
            return vision;
        }
    }
    return std::nullopt;
}

std::optional<core::Mat4> color_filter_matrix(const ColorFilter& filter) noexcept {
    const float strength =
        std::isfinite(filter.strength) ? std::clamp(filter.strength, 0.0f, 1.0f) : 0.0f;
    if (filter.vision == ColorVision::Typical || strength == 0.0f) {
        return std::nullopt;
    }
    const Rows& seen = filter.vision == ColorVision::Protanopia     ? k_protanopia
                       : filter.vision == ColorVision::Deuteranopia ? k_deuteranopia
                                                                    : k_tritanopia;
    const Rows& shift = filter.vision == ColorVision::Tritanopia ? k_shift_blue : k_shift_red;

    Rows full{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            if (filter.simulate) {
                full[row][column] = seen[row][column];
                continue;
            }
            // The color, plus what they lose of it moved to where they see it.
            full[row][column] = k_identity[row][column];
            for (std::size_t lost = 0; lost < 3; ++lost) {
                full[row][column] +=
                    shift[row][lost] * (k_identity[lost][column] - seen[lost][column]);
            }
        }
    }
    const auto column = [&](std::size_t at) {
        const auto part = [&](std::size_t row) {
            return std::lerp(k_identity[row][at], full[row][at], strength);
        };
        return core::Vec4{part(0), part(1), part(2), 0.0f};
    };
    core::Mat4 matrix;
    matrix.columns[0] = column(0);
    matrix.columns[1] = column(1);
    matrix.columns[2] = column(2);
    return matrix;
}

} // namespace dream::runtime
