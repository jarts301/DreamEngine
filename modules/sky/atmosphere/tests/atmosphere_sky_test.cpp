#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/sky/sky.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_sky_atmosphere(core::ModuleRegistry& registry);
}

using namespace dream;
using core::Vec3;
using doctest::Approx;

namespace {

std::unique_ptr<sky::Skies> skies() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_sky_atmosphere(registry).has_value());
    const std::array<std::string, 1> preference{"atmosphere"};
    auto made = registry.create<sky::Skies>(preference, core::Config{});
    REQUIRE(made.has_value());
    return std::move(made.value().instance);
}

std::unique_ptr<sky::Sky> through(const sky::Air& air) {
    auto made = skies()->create(air);
    REQUIRE(made.has_value());
    return std::move(made).value();
}

// A direction so many degrees over the horizon, around +Y from +Z.
Vec3 at(float height, float around = 0.0f) {
    constexpr float k_degrees = 3.14159265f / 180.0f;
    const float level = std::cos(height * k_degrees);
    return {level * std::sin(around * k_degrees), std::sin(height * k_degrees),
            level * std::cos(around * k_degrees)};
}

Vec3 look(const sky::Sky& sky, Vec3 to_sun, Vec3 direction) {
    Vec3 light{};
    sky.look(to_sun, {&direction, 1}, {&light, 1});
    return light;
}

} // namespace

TEST_CASE("The sun is white overhead, red as it sets, and gone after") {
    const auto sky = through({});
    const Vec3 noon = sky->sunlight(at(90.0f));
    CHECK(noon.x == Approx(1.0f).epsilon(0.02));
    CHECK(noon.y == Approx(1.0f).epsilon(0.02));
    CHECK(noon.z == Approx(1.0f).epsilon(0.02));
    const Vec3 low = sky->sunlight(at(3.0f));
    CHECK(low.x < noon.x);
    CHECK(low.x > 2.0f * low.z);
    CHECK(low.x > low.y);
    CHECK(core::length(sky->sunlight(at(-3.0f))) == 0.0f);
}

TEST_CASE("The sky is blue by day, and paler at the horizon") {
    const auto sky = through({});
    const Vec3 up = look(*sky, at(50.0f), at(90.0f));
    CHECK(up.z > 1.5f * up.x);
    CHECK(up.z > up.y);
    // Bright, but well below the sun's own light.
    CHECK(up.z > 0.05f);
    CHECK(up.z < 1.0f);
    const Vec3 edge = look(*sky, at(50.0f), at(2.0f, 180.0f));
    CHECK(edge.z > up.z);
    CHECK(edge.z / edge.x < up.z / up.x);
}

TEST_CASE("At sunset, the sky is warm toward the sun and dims after it") {
    const auto sky = through({});
    const Vec3 toward = look(*sky, at(1.0f), at(3.0f));
    CHECK(toward.x > toward.z);
    const Vec3 away = look(*sky, at(1.0f), at(60.0f, 180.0f));
    CHECK(away.z > away.x);
    float before = std::numeric_limits<float>::max();
    for (const float height : {20.0f, 0.0f, -4.0f, -8.0f, -14.0f, -40.0f}) {
        CAPTURE(height);
        const float now = look(*sky, at(height), at(90.0f)).y;
        CHECK(now >= 0.0f);
        CHECK(now < before);
        before = now;
    }
    CHECK(before < 1e-4f);
}

TEST_CASE("Haze whitens the sky around the sun, and the ground shows below the horizon") {
    const auto clear = through({.haze = 0.5f});
    const auto milky = through({.haze = 8.0f});
    const Vec3 sun = at(40.0f);
    const Vec3 beside_clear = look(*clear, sun, at(32.0f));
    const Vec3 beside_milky = look(*milky, sun, at(32.0f));
    CHECK(beside_milky.x > beside_clear.x);
    CHECK(beside_milky.z / beside_milky.x < beside_clear.z / beside_clear.x);

    const auto grass = through({.ground = {0.05f, 0.3f, 0.05f}});
    const Vec3 below = look(*grass, sun, at(-60.0f));
    CHECK(below.y > 2.0f * below.x);
    CHECK(below.y > 2.0f * below.z);
}

TEST_CASE("Every direction has light that is a number, wherever the sun and the scene are") {
    for (const float altitude : {-500.0f, 0.0f, 3000.0f, 500000.0f}) {
        const auto sky = through({.haze = 0.0f, .altitude = altitude});
        for (const float sun : {90.0f, 0.0f, -0.3f, -90.0f}) {
            for (const float height : {90.0f, 0.1f, 0.0f, -0.1f, -90.0f}) {
                const Vec3 light = look(*sky, at(sun), at(height));
                CAPTURE(altitude);
                CAPTURE(sun);
                CAPTURE(height);
                CHECK(std::isfinite(light.x + light.y + light.z));
                CHECK(light.x >= 0.0f);
                CHECK(light.z >= 0.0f);
            }
        }
    }
}

TEST_CASE("Air that can't be is refused") {
    const auto made = skies();
    CHECK_FALSE(made->create({.haze = -1.0f}).has_value());
    CHECK_FALSE(made->create({.haze = std::numeric_limits<float>::quiet_NaN()}).has_value());
    CHECK_FALSE(made->create({.ground = {2.0f, 0.0f, 0.0f}}).has_value());
    CHECK_FALSE(made->create({.altitude = std::numeric_limits<float>::infinity()}).has_value());
}
