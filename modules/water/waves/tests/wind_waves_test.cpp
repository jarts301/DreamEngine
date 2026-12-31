#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/water/water.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_water_waves(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::water;
using doctest::Approx;

namespace {

core::Result<std::vector<Wave>> raise(const Weather& weather) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_water_waves(registry).has_value());
    const std::array<std::string, 1> preference{"waves"};
    auto made = registry.create<Waves>(preference, core::Config{});
    REQUIRE(made.has_value());
    return made.value().instance->raise(weather);
}

} // namespace

TEST_CASE("waves are as high as asked, the longest first, and mostly go with the wind") {
    const auto waves = raise({.way = {0.0f, 3.0f}, .height = 0.4f, .longest = 10.0f});
    REQUIRE(waves.has_value());
    REQUIRE(waves.value().size() == k_most_waves);
    CHECK(waves.value().front().length == Approx(10.0f));
    CHECK(std::ranges::is_sorted(waves.value(), std::ranges::greater{}, &Wave::length));
    float together = 0.0f;
    for (const Wave& wave : waves.value()) {
        together += wave.height;
        CHECK(core::length(core::Vec3{wave.way.x, 0.0f, wave.way.y}) == Approx(1.0f));
        CHECK(wave.way.y > 0.4f);
    }
    CHECK(together == Approx(0.2f));
}

TEST_CASE("still weather has no waves, and high ones aren't steeper than water can be") {
    CHECK(raise({.height = 0.0f}).value().empty());
    const auto high = raise({.height = 50.0f, .longest = 5.0f});
    REQUIRE(high.has_value());
    for (const Wave& wave : high.value()) {
        CHECK(wave.height * k_full_turn / wave.length < 0.36f);
    }
}

TEST_CASE("weather that can't be fails") {
    CHECK_FALSE(raise({.height = -1.0f}).has_value());
    CHECK_FALSE(raise({.longest = 0.0f}).has_value());
    CHECK_FALSE(raise({.height = std::numeric_limits<float>::quiet_NaN()}).has_value());
}

TEST_CASE("the height and slope of a place agree, and hold after hours") {
    const std::vector<Wave> waves = raise({.height = 0.5f, .longest = 6.0f}).value();
    for (const double seconds : {0.0, 12.5, 40000.0}) {
        const Spot here = spot_at(waves, 3.0f, -2.0f, seconds);
        constexpr float k_step = 0.01f;
        const float along_x = (spot_at(waves, 3.0f + k_step, -2.0f, seconds).height -
                               spot_at(waves, 3.0f - k_step, -2.0f, seconds).height) /
                              (2.0f * k_step);
        const float along_z = (spot_at(waves, 3.0f, -2.0f + k_step, seconds).height -
                               spot_at(waves, 3.0f, -2.0f - k_step, seconds).height) /
                              (2.0f * k_step);
        CHECK(-here.normal.x / here.normal.y == Approx(along_x).epsilon(0.02));
        CHECK(-here.normal.z / here.normal.y == Approx(along_z).epsilon(0.02));
        CHECK(std::abs(here.height) < 0.3f);
    }
}

TEST_CASE("a wave goes the way it says") {
    const std::vector<Wave> one{{.way = {1.0f, 0.0f}, .length = 4.0f, .height = 0.1f}};
    CHECK(spot_at(one, 0.0f, 0.0f, 0.0).height > 0.1f);
    // A quarter of its turn later, its crest is a quarter of its length farther.
    const double quarter = 0.25 * k_full_turn / turn_rate(4.0f);
    CHECK(spot_at(one, 1.0f, 0.0f, quarter).height > 0.1f);
    CHECK(spot_at(one, 0.0f, 0.0f, quarter).height < 0.01f);
}
