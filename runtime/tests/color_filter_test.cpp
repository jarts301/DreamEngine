#include "dream/runtime/color_filter.h"

#include "dream/core/math/vector.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <ostream> // Needed for doctest to print std::string_view.

using namespace dream;
using namespace dream::runtime;
using core::Vec4;

namespace {

Vec4 through(const ColorFilter& filter, Vec4 color) {
    const auto matrix = color_filter_matrix(filter);
    const Vec4 out = matrix.has_value() ? *matrix * color : color;
    // As the renderers do.
    return Vec4{std::clamp(out.x, 0.0f, 1.0f), std::clamp(out.y, 0.0f, 1.0f),
                std::clamp(out.z, 0.0f, 1.0f), 1.0f};
}

float apart(Vec4 a, Vec4 b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

} // namespace

TEST_CASE("A color filter that changes nothing has no matrix") {
    CHECK_FALSE(color_filter_matrix({}).has_value());
    CHECK_FALSE(color_filter_matrix({.vision = ColorVision::Protanopia, .strength = 0.0f}));
    CHECK_FALSE(color_filter_matrix({.vision = ColorVision::Protanopia,
                                     .strength = std::numeric_limits<float>::quiet_NaN()}));
}

TEST_CASE("Color filters leave greys as they are") {
    for (const ColorVision vision : k_color_visions) {
        for (const bool simulate : {false, true}) {
            for (const float grey : {0.0f, 0.5f, 1.0f}) {
                const Vec4 out = through({.vision = vision, .simulate = simulate},
                                         Vec4{grey, grey, grey, 1.0f});
                CHECK(apart(out, Vec4{grey, grey, grey, 1.0f}) < 0.001f);
            }
        }
    }
}

TEST_CASE("Color filters set apart colors that look alike without them") {
    struct Pair {
        ColorVision vision;
        Vec4 a;
        Vec4 b;
    };
    // Each pair is one these players confuse: red and green, then blue and green.
    for (const Pair& pair :
         {Pair{ColorVision::Protanopia, {0.60f, 0.05f, 0.05f, 1.0f}, {0.09f, 0.12f, 0.05f, 1.0f}},
          Pair{ColorVision::Deuteranopia, {0.60f, 0.10f, 0.05f, 1.0f}, {0.15f, 0.30f, 0.05f, 1.0f}},
          Pair{ColorVision::Tritanopia, {0.05f, 0.30f, 0.60f, 1.0f}, {0.05f, 0.45f, 0.25f, 1.0f}}}) {
        CAPTURE(to_string(pair.vision));
        const ColorFilter seen{.vision = pair.vision, .simulate = true};
        const ColorFilter helped{.vision = pair.vision};
        const float before = apart(through(seen, pair.a), through(seen, pair.b));
        const float after = apart(through(seen, through(helped, pair.a)),
                                  through(seen, through(helped, pair.b)));
        CHECK(after > before * 1.2f);
    }
}

TEST_CASE("A color filter's strength goes evenly from none to all of it") {
    const Vec4 red{1.0f, 0.0f, 0.0f, 1.0f};
    const ColorFilter full{.vision = ColorVision::Deuteranopia};
    const Vec4 half = through({.vision = ColorVision::Deuteranopia, .strength = 0.5f}, red);
    CHECK(half.y == doctest::Approx(through(full, red).y * 0.5f));
    // Out of range is kept to the range.
    CHECK(apart(through({.vision = ColorVision::Deuteranopia, .strength = 7.0f}, red),
                through(full, red)) == doctest::Approx(0.0f));
}

TEST_CASE("Color visions are read by the names they are kept as") {
    for (const ColorVision vision : k_color_visions) {
        CHECK(parse_color_vision(to_string(vision)) == vision);
    }
    CHECK_FALSE(parse_color_vision("x-ray").has_value());
}
