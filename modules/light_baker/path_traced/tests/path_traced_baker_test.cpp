#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/light_baker/light_baker.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_light_baker_path_traced(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::light_baker;
using core::Vec3;
using core::Vec4;
using doctest::Approx;

namespace {

core::Result<std::unique_ptr<LitPlace>> lit(Place place) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_light_baker_path_traced(registry).has_value());
    const std::array<std::string, 1> preference{"path_traced"};
    auto made = registry.create<LightBaker>(preference, core::Config{});
    REQUIRE(made.has_value());
    return made.value().instance->light(std::move(place));
}

// Four corners, counter-clockwise from its front.
void add_square(Place& place, std::array<Vec3, 4> corners, const Surface& surface) {
    const auto first = static_cast<std::uint32_t>(place.vertices.size());
    const std::array<core::Vec2, 4> uvs{{{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}};
    for (std::size_t corner = 0; corner < 4; ++corner) {
        place.vertices.push_back({corners[corner], uvs[corner]});
    }
    const auto look = static_cast<std::uint32_t>(place.surfaces.size());
    place.surfaces.push_back(surface);
    place.triangles.push_back({{first, first + 1, first + 2}, look});
    place.triangles.push_back({{first, first + 2, first + 3}, look});
}

// A floor of 20 by 20 meters at y = 0, seen from above.
void add_floor(Place& place, const Surface& surface) {
    add_square(place,
               {{{-10.0f, 0.0f, 10.0f},
                 {10.0f, 0.0f, 10.0f},
                 {10.0f, 0.0f, -10.0f},
                 {-10.0f, 0.0f, -10.0f}}},
               surface);
}

// A box around the origin whose insides are seen, or its outsides.
void add_box(Place& place, float half, bool inside, const Surface& surface) {
    for (int axis = 0; axis < 3; ++axis) {
        for (const float side : {-1.0f, 1.0f}) {
            const auto corner = [&](float u, float v) {
                std::array<float, 3> at{};
                at[static_cast<std::size_t>(axis)] = side * half;
                at[static_cast<std::size_t>((axis + 1) % 3)] = u * half;
                at[static_cast<std::size_t>((axis + 2) % 3)] = v * half;
                return Vec3{at[0], at[1], at[2]};
            };
            std::array<Vec3, 4> corners{corner(-1.0f, -1.0f), corner(1.0f, -1.0f),
                                        corner(1.0f, 1.0f), corner(-1.0f, 1.0f)};
            if ((side < 0.0f) != inside) {
                std::swap(corners[1], corners[3]);
            }
            add_square(place, corners, surface);
        }
    }
}

Vec3 looked(const LitPlace& place, Vec3 from, Vec3 way, const Effort& effort) {
    const std::array<Vec3, 1> ways{core::normalized(way)};
    std::array<Vec3, 1> light;
    place.look(from, ways, effort, light);
    return light[0];
}

Probe gathered(const LitPlace& place, Vec3 point, const Effort& effort) {
    const std::array<Vec3, 1> points{point};
    std::array<Probe, 1> probes;
    place.gather(points, effort, probes);
    return probes[0];
}

} // namespace

TEST_CASE("Directions unfold to a square and back") {
    for (const Vec3 way : {Vec3{1, 0, 0}, Vec3{0, -1, 0}, Vec3{0.3f, 0.5f, -0.8f},
                           Vec3{-0.6f, 0.1f, 0.2f}, Vec3{-0.2f, -0.7f, -0.4f}}) {
        const Vec3 unit = core::normalized(way);
        CHECK(core::dot(fold(unfold(unit)), unit) == Approx(1.0f).epsilon(1e-4));
    }
}

TEST_CASE("Nothing there leaves the light all around") {
    Place place;
    place.around = {0.3f, 0.2f, 0.1f};
    const auto made = lit(place);
    REQUIRE(made.has_value());
    CHECK(looked(*made.value(), {}, {0, 1, 0}, {}).x == Approx(0.3f));
    const Probe probe = gathered(*made.value(), {}, {.farthest = 12.0f});
    CHECK(probe.light[0].y == Approx(0.2f));
    CHECK(core::length(probe.light[1]) < 0.01f);
    CHECK(probe.distances[0].x == Approx(12.0f));
    CHECK(probe.buried == 0.0f);
}

TEST_CASE("The sky's picture lies as the renderer's") {
    Place place;
    // Down the image: up, level, down. Across: from +Z over -X, -Z and +X.
    place.sky = {.width = 4, .height = 3, .texels = std::vector<Vec4>(12)};
    place.sky.texels[0] = place.sky.texels[1] = place.sky.texels[2] =
        place.sky.texels[3] = {5, 0, 0, 1};
    place.sky.texels[4 + 3] = {0, 7, 0, 1};
    const auto made = lit(place);
    REQUIRE(made.has_value());
    CHECK(looked(*made.value(), {}, {0, 1, 0}, {}).x == Approx(5.0f));
    // The last quarter: from +X to +Z.
    CHECK(looked(*made.value(), {}, {1, 0, 1}, {}).y == Approx(7.0f));
    CHECK(looked(*made.value(), {}, {-1, 0, 1}, {}).y == 0.0f);
}

TEST_CASE("A lamp lights a floor as the renderer does") {
    Place place;
    add_floor(place, {.color = {0.5f, 0.25f, 1.0f}});
    place.lamps.push_back(
        {.position = {0.0f, 2.0f, 0.0f}, .light = {8.0f, 8.0f, 8.0f}, .range = 100.0f});
    const auto made = lit(place);
    REQUIRE(made.has_value());
    // 8 over the distance's square, and the floor is flat, so nothing bounces back to it.
    const Vec3 under = looked(*made.value(), {1.0f, 1.0f, 0.0f}, {-1, -1, 0}, {.rays = 1});
    CHECK(under.x == Approx(0.5f * 2.0f).epsilon(0.001));
    CHECK(under.y == Approx(0.25f * 2.0f).epsilon(0.001));
    // A probe over the floor gets the floor's light, from below, and none of the lamp's own.
    const Probe over = gathered(*made.value(), {0.0f, 1.0f, 0.0f}, {.rays = 1024});
    CHECK(over.light[0].x > 0.1f);
    CHECK(over.light[2].x < -0.1f);

    SUBCASE("a spot keeps to its cone") {
        place.lamps[0].direction = Vec3{0.0f, -1.0f, 0.0f};
        place.lamps[0].inner_cosine = 0.95f;
        place.lamps[0].outer_cosine = 0.9f;
        const auto spot = lit(place);
        REQUIRE(spot.has_value());
        CHECK(looked(*spot.value(), {0, 1, 0}, {0, -1, 0}, {.rays = 1}).x == Approx(1.0f));
        CHECK(looked(*spot.value(), {3, 1, 0}, {0, -1, 0}, {.rays = 1}).x == 0.0f);
    }
    SUBCASE("and what is in the way shades it") {
        add_square(place, {{{-1, 1.5f, 1}, {1, 1.5f, 1}, {1, 1.5f, -1}, {-1, 1.5f, -1}}}, {});
        const auto shaded = lit(place);
        REQUIRE(shaded.has_value());
        CHECK(looked(*shaded.value(), {0, 1, 0}, {0, -1, 0}, {.rays = 1, .bounces = 0}).x == 0.0f);
        CHECK(looked(*shaded.value(), {8, 1, 0}, {0, -1, 0}, {.rays = 1, .bounces = 0}).x > 0.0f);
    }
}

TEST_CASE("The sun shines through a hole in a picture") {
    Place place;
    add_floor(place, {.color = {1.0f, 1.0f, 1.0f}});
    place.sun = Sun{.light = {3.0f, 3.0f, 3.0f}};
    // Two texels: one there, and one a hole.
    place.images.push_back({.width = 2, .height = 1, .texels = {{1, 1, 1, 1}, {1, 1, 1, 0}}});
    add_square(place, {{{-2, 2, 1}, {2, 2, 1}, {2, 2, -1}, {-2, 2, -1}}},
               {.image = 0, .cutoff = 0.5f, .double_sided = true});
    const auto made = lit(place);
    REQUIRE(made.has_value());
    const Effort once{.rays = 1, .bounces = 0};
    CHECK(looked(*made.value(), {-1, 1, 0}, {0, -1, 0}, once).x == 0.0f);
    CHECK(looked(*made.value(), {1, 1, 0}, {0, -1, 0}, once).x == Approx(3.0f));
}

TEST_CASE("Light adds up over its bounces in a closed room") {
    Place place;
    // Every wall gives off 1 and sends on half of what it gets: 1 + 1/2 + 1/4 and so on.
    add_box(place, 2.0f, true, {.color = {0.5f, 0.5f, 0.5f}, .glow = {1.0f, 1.0f, 1.0f}});
    const auto made = lit(place);
    REQUIRE(made.has_value());
    const Probe probe = gathered(*made.value(), {0.3f, -0.2f, 0.5f}, {.rays = 4096, .bounces = 40});
    CHECK(probe.light[0].x == Approx(2.0f).epsilon(0.02));
    CHECK(core::length(Vec3{probe.light[1].x, probe.light[2].x, probe.light[3].x}) < 0.08f);
    CHECK(probe.buried == 0.0f);
    // From 1.5 m to the nearest wall to the corners.
    for (const core::Vec2& distance : probe.distances) {
        CHECK(distance.x > 1.4f);
        CHECK(distance.x < 5.0f);
        CHECK(distance.y >= distance.x * distance.x * 0.999f);
    }
}

TEST_CASE("A red wall reddens what is beside it, on the side of the wall") {
    Place place;
    add_floor(place, {.color = {0.8f, 0.8f, 0.8f}});
    add_square(place, {{{-2, 0, -5}, {-2, 0, 5}, {-2, 5, 5}, {-2, 5, -5}}},
               {.color = {0.9f, 0.1f, 0.1f}, .double_sided = true});
    place.sun = Sun{.to_sun = core::normalized(Vec3{1.0f, 1.0f, 0.0f})};
    const auto made = lit(place);
    REQUIRE(made.has_value());
    const Probe probe = gathered(*made.value(), {-1.0f, 1.5f, 0.0f}, {.rays = 2048});
    CHECK(probe.light[0].x > probe.light[0].y * 1.2f);
    CHECK(probe.light[1].x < -0.1f);
    // On every side there is some light, or none, but never less.
    for (const Vec3 n : {Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, -1, 0}}) {
        const float red = probe.light[0].x + probe.light[1].x * n.x + probe.light[2].x * n.y +
                          probe.light[3].x * n.z;
        CHECK(red >= -1e-5f);
    }
}

TEST_CASE("A point inside of something is dark, and says so") {
    Place place;
    add_box(place, 1.0f, false, {.glow = {1.0f, 1.0f, 1.0f}});
    place.around = {1.0f, 1.0f, 1.0f};
    const auto made = lit(place);
    REQUIRE(made.has_value());
    CHECK(gathered(*made.value(), {}, {}).buried == 1.0f);
    CHECK(gathered(*made.value(), {}, {}).light[0].x == 0.0f);
    CHECK(gathered(*made.value(), {3, 0, 0}, {}).buried == 0.0f);
}

TEST_CASE("The nearest of many triangles is found") {
    Place place;
    std::uint32_t state = 1;
    const auto number = [&state] {
        state = state * 1664525U + 1013904223U;
        return static_cast<float>(state >> 8U) / 16777216.0f;
    };
    for (std::uint32_t index = 0; index < 500; ++index) {
        const Vec3 at{number() * 10 - 5, number() * 10 - 5, number() * 10 - 5};
        for (int corner = 0; corner < 3; ++corner) {
            place.vertices.push_back({at + Vec3{number(), number(), number()} * 2.0f, {}});
        }
        place.triangles.push_back({{index * 3, index * 3 + 1, index * 3 + 2}, index});
        const auto name = static_cast<float>(index + 1);
        place.surfaces.push_back({.color = {}, .glow = {name, name, name}, .double_sided = true});
    }
    const auto made = lit(place);
    REQUIRE(made.has_value());
    int met = 0;
    for (int turn = 0; turn < 400; ++turn) {
        const Vec3 from{number() * 14 - 7, number() * 14 - 7, number() * 14 - 7};
        const Vec3 way = core::normalized(Vec3{number() - 0.5f, number() - 0.5f, number() - 0.5f});
        // The same by hand, one after the other.
        float nearest = std::numeric_limits<float>::max();
        float expected = 0.0f;
        for (std::uint32_t index = 0; index < 500; ++index) {
            const Vec3 a = place.vertices[index * 3].position;
            const Vec3 b = place.vertices[index * 3 + 1].position;
            const Vec3 c = place.vertices[index * 3 + 2].position;
            const Vec3 normal = core::cross(b - a, c - a);
            const float distance = core::dot(a - from, normal) / core::dot(way, normal);
            const Vec3 point = from + way * distance;
            const bool inside = core::dot(core::cross(b - a, point - a), normal) >= 0.0f &&
                                core::dot(core::cross(c - b, point - b), normal) >= 0.0f &&
                                core::dot(core::cross(a - c, point - c), normal) >= 0.0f;
            if (inside && distance > 0.0f && distance < nearest) {
                nearest = distance;
                expected = static_cast<float>(index + 1);
            }
        }
        met += expected > 0.0f ? 1 : 0;
        CHECK(looked(*made.value(), from, way, {.rays = 1}).x == Approx(expected));
    }
    CHECK(met > 50);
}

TEST_CASE("The work can be split in any way") {
    Place place;
    add_box(place, 2.0f, true, {});
    place.lamps.push_back({.position = {0.5f, 1.0f, 0.0f}});
    const auto made = lit(place);
    REQUIRE(made.has_value());
    const std::array<Vec3, 3> points{{{0, 0, 0}, {1, 0, 0}, {0, 1, 1}}};
    std::array<Probe, 3> together;
    made.value()->gather(points, {}, together);
    for (std::size_t index = 0; index < points.size(); ++index) {
        const Probe alone = gathered(*made.value(), points[index], {});
        CHECK(alone.light[0].x == together[index].light[0].x);
        CHECK(alone.light[2].y == together[index].light[2].y);
    }
}

TEST_CASE("A place that doesn't hold together is refused") {
    Place place;
    add_floor(place, {});
    SUBCASE("a corner that isn't there") {
        place.triangles[0].corners[1] = 99;
    }
    SUBCASE("a surface that isn't there") {
        place.triangles[0].surface = 5;
    }
    SUBCASE("an image that isn't there") {
        place.surfaces[0].image = 0;
    }
    SUBCASE("an image with too few texels") {
        place.images.push_back({.width = 2, .height = 2, .texels = {{1, 1, 1, 1}}});
    }
    SUBCASE("a sky with too few texels") {
        place.sky = {.width = 2, .height = 2, .texels = {}};
    }
    SUBCASE("a place that is no number") {
        place.vertices[0].position.x = std::numeric_limits<float>::quiet_NaN();
    }
    CHECK_FALSE(lit(place).has_value());
}
