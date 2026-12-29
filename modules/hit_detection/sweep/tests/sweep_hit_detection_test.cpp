#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/hit_detection/hit_detection.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_hit_detection_sweep(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::hit_detection;
using core::Vec3;
using doctest::Approx;

std::unique_ptr<HitDetection> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_hit_detection_sweep(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"sweep"};
    return std::move(registry.create<HitDetection>(preference, config).value().instance);
}

// A 1 m blade from the origin, pointing `degrees` around from +X toward +Z.
Capsule blade(float degrees) {
    const float angle = core::radians(degrees);
    return {{}, {std::cos(angle), 0.0f, std::sin(angle)}, 0.02f};
}

Moving still(Vec3 at, float radius) {
    const Capsule ball{at, at, radius};
    return {ball, ball};
}

std::vector<Hit> find(const Strike& strike, const std::vector<Target>& targets) {
    std::vector<Hit> hits;
    make()->find(std::vector<Strike>{strike}, targets, hits);
    return hits;
}

} // namespace

TEST_CASE("Sweep finds what a swing passes through between two frames") {
    // Its tip goes round to the other side, past a ball that neither end of the swing touches.
    const Strike swing{.shape = {blade(0.0f), blade(120.0f)}, .owner = 1};
    const float angle = core::radians(60.0f);
    const Vec3 on_arc{0.95f * std::cos(angle), 0.0f, 0.95f * std::sin(angle)};
    const std::vector<Hit> hits = find(swing, {{.shape = still(on_arc, 0.1f), .owner = 2}});
    REQUIRE(hits.size() == 1);
    // It meets the ball's near side a little before pointing at its middle.
    const float early = std::asin(0.12f / 0.95f) * 180.0f / core::k_pi;
    CHECK(hits[0].when == Approx((60.0f - early) / 120.0f).epsilon(0.01));
    CHECK(core::length(hits[0].point - on_arc) == Approx(0.1f).epsilon(0.02));
    CHECK(core::dot(hits[0].normal, core::normalized(hits[0].point - on_arc)) > 0.99f);

    // Past its reach, nothing.
    CHECK(find(swing, {{.shape = still(on_arc * 1.4f, 0.1f), .owner = 2}}).empty());
    // Nor where the straight way between its ends would have gone, short of the arc.
    const Strike thrust{.shape = {{{1.0f, 0.0f, 0.0f}, {1.2f, 0.0f, 0.0f}, 0.02f},
                                  {{1.0f, 1.0f, 0.0f}, {1.2f, 1.0f, 0.0f}, 0.02f}},
                        .owner = 1};
    CHECK(find(thrust, {{.shape = still({0.8f, 0.5f, 0.0f}, 0.1f), .owner = 2}}).empty());
}

TEST_CASE("Sweep leaves out its owner and other groups") {
    const Strike swing{.shape = {blade(0.0f), blade(90.0f)}, .owner = 1, .groups = 2};
    const Moving ball = still({0.5f, 0.0f, 0.5f}, 0.2f);
    CHECK(find(swing, {{.shape = ball, .owner = 1, .groups = 2}}).empty());
    CHECK(find(swing, {{.shape = ball, .owner = 2, .groups = 1}}).empty());
    CHECK(find(swing, {{.shape = ball, .owner = 2, .groups = 3}}).size() == 1);
}

TEST_CASE("Sweep tells hits in the order they happen") {
    const Strike swing{.shape = {blade(0.0f), blade(90.0f)}, .owner = 1};
    const auto at = [](float degrees) {
        const float angle = core::radians(degrees);
        return still({0.8f * std::cos(angle), 0.0f, 0.8f * std::sin(angle)}, 0.05f);
    };
    const std::vector<Hit> hits =
        find(swing, {{.shape = at(70.0f), .owner = 2}, {.shape = at(20.0f), .owner = 3}});
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].target == 1);
    CHECK(hits[1].target == 0);
    CHECK(hits[0].when < hits[1].when);
}

TEST_CASE("Sweep follows targets that move, and touches at once what it starts in") {
    // Two balls pass each other head on, each ending where the other began.
    const Strike ball{.shape = {{{}, {}, 0.1f}, {{2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 0.1f}},
                      .owner = 1};
    const Target other{.shape = {{{2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 0.1f}, {{}, {}, 0.1f}},
                       .owner = 2};
    const std::vector<Hit> hits = find(ball, {other});
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].when == Approx(0.45f).epsilon(0.01));

    const std::vector<Hit> inside = find({.shape = still({}, 0.1f), .owner = 1},
                                         {{.shape = still({0.05f, 0.0f, 0.0f}, 0.1f), .owner = 2}});
    REQUIRE(inside.size() == 1);
    CHECK(inside[0].when == 0.0f);
    CHECK(std::isfinite(inside[0].normal.x));
    // Even in the very same place, or a blade turned right around.
    CHECK(find({.shape = still({}, 0.1f), .owner = 1}, {{.shape = still({}, 0.1f), .owner = 2}})
              .size() == 1);
    CHECK(find({.shape = {blade(0.0f), blade(180.0f)}, .owner = 1},
               {{.shape = still({}, 0.1f), .owner = 2}})
              .size() == 1);
}

TEST_CASE("Sweep doesn't give up on what slides along close by") {
    // 4 mm over a long bar that swells by 2 cm, so they touch a fifth of the way along.
    const Vec3 start{0.0f, 0.204f, 0.0f};
    const Vec3 end{3.0f, 0.204f, 0.0f};
    const Strike ball{.shape = {{start, start, 0.1f}, {end, end, 0.1f}}, .owner = 1};
    const Vec3 far_end{5.0f, 0.0f, 0.0f};
    const Target bar{.shape = {{{}, far_end, 0.1f}, {{}, far_end, 0.12f}}, .owner = 2};
    const std::vector<Hit> hits = find(ball, {bar});
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].when > 0.1f);
    CHECK(hits[0].when < 0.25f);
}
