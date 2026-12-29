#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/navigation/navigation.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_navigation_recast(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::navigation;
using core::Vec3;

core::Result<core::CreatedModule<Navigation>> create(const char* settings = "") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_navigation_recast(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"recast"};
    return registry.create<Navigation>(preference, config);
}

std::unique_ptr<Navigation> make(std::vector<WalkerKind> kinds = {WalkerKind{.name = "person"}}) {
    auto made = std::move(create().value().instance);
    REQUIRE(made->set_kinds(kinds).has_value());
    return made;
}

Surface box(Vec3 min, Vec3 max) {
    Surface surface;
    for (int i = 0; i < 8; ++i) {
        surface.vertices.push_back({(i & 1) != 0 ? max.x : min.x, (i & 2) != 0 ? max.y : min.y,
                                    (i & 4) != 0 ? max.z : min.z});
    }
    surface.indices = {0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4,
                       2, 6, 7, 2, 7, 3, 0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6};
    return surface;
}

float length_of(Vec3 from, const std::vector<Vec3>& corners) {
    float length = 0.0f;
    for (const Vec3 corner : corners) {
        length += core::length(corner - from);
        from = corner;
    }
    return length;
}

// A floor with its top at 0, and a wall across it at x = 0 with a gap at its far end.
void add_room(Navigation& ways) {
    ways.add_piece(box({-12.0f, -0.5f, -6.0f}, {12.0f, 0.0f, 6.0f}));
    ways.add_piece(box({-0.2f, 0.0f, -6.0f}, {0.2f, 3.0f, 4.0f}));
}

} // namespace

TEST_CASE("A path goes around a wall, through the gap") {
    const auto ways = make();
    add_room(*ways);
    ways->finish();
    std::vector<Vec3> corners;
    const Vec3 from{-3.0f, 0.0f, -4.0f};
    const Vec3 to{3.0f, 0.0f, -4.0f};
    CHECK(ways->find_path(0, from, to, corners) == Found::Whole);
    REQUIRE(corners.size() >= 2);
    CHECK(core::length(corners.back() - to) < 0.25f);
    // Past the wall's end, and as far from it as the walker is wide.
    const float farthest = std::ranges::max(corners, {}, &Vec3::z).z;
    CHECK(farthest > 4.2f);
    CHECK(farthest < 5.2f);
    CHECK(length_of(from, corners) > 16.0f);
    CHECK(length_of(from, corners) < 20.0f);
}

TEST_CASE("A closed door ends the path in front of it, and an open one lets it through") {
    const auto ways = make();
    add_room(*ways);
    const PieceHandle door = ways->add_piece(box({-0.2f, 0.0f, 4.0f}, {0.2f, 3.0f, 6.0f}));
    ways->finish();
    std::vector<Vec3> corners;
    CHECK(ways->find_path(0, {-3.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f}, corners) == Found::Part);
    REQUIRE_FALSE(corners.empty());
    CHECK(corners.back().x < 0.0f);

    const std::uint64_t before = ways->version();
    ways->remove_piece(door);
    // Worked out on its own, while the game runs.
    for (int i = 0; i < 2000 && ways->version() == before; ++i) {
        ways->update();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ways->finish();
    CHECK(ways->version() > before);
    CHECK(ways->find_path(0, {-3.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f}, corners) == Found::Whole);
}

TEST_CASE("Steps that a walker climbs are ways, and higher ones aren't") {
    const auto ways = make();
    ways->add_piece(box({-5.0f, -0.5f, -3.0f}, {5.0f, 0.0f, 3.0f}));
    for (int i = 0; i < 5; ++i) {
        const float x = 1.0f + static_cast<float>(i) * 0.4f;
        ways->add_piece(box({x, 0.0f, -3.0f}, {5.0f, 0.3f * static_cast<float>(i + 1), 0.0f}));
    }
    // A block of the same height without steps.
    ways->add_piece(box({-5.0f, 0.0f, -3.0f}, {-2.0f, 1.5f, 3.0f}));
    ways->finish();
    std::vector<Vec3> corners;
    CHECK(ways->find_path(0, {0.0f, 0.0f, -1.5f}, {4.0f, 1.5f, -1.5f}, corners) == Found::Whole);
    REQUIRE_FALSE(corners.empty());
    CHECK(corners.back().y == doctest::Approx(1.5f).epsilon(0.1));
    CHECK(ways->find_path(0, {0.0f, 0.0f, -1.5f}, {-4.0f, 1.5f, -1.5f}, corners) == Found::Part);
}

TEST_CASE("Each kind of walker has its own ways") {
    const auto ways = make({WalkerKind{.name = "person", .radius = 0.3f},
                            WalkerKind{.name = "giant", .radius = 1.2f, .height = 3.0f}});
    ways->add_piece(box({-6.0f, -0.5f, -3.0f}, {6.0f, 0.0f, 3.0f}));
    // A doorway 1.2 m wide.
    ways->add_piece(box({-0.2f, 0.0f, -3.0f}, {0.2f, 3.0f, -0.6f}));
    ways->add_piece(box({-0.2f, 0.0f, 0.6f}, {0.2f, 3.0f, 3.0f}));
    ways->finish();
    std::vector<Vec3> corners;
    const Vec3 from{-3.0f, 0.0f, 0.0f};
    const Vec3 to{3.0f, 0.0f, 0.0f};
    CHECK(ways->find_path(0, from, to, corners) == Found::Whole);
    CHECK(ways->find_path(1, from, to, corners) == Found::Part);
    CHECK(ways->find_path(2, from, to, corners) == Found::Nothing);
}

TEST_CASE("Ways cross the squares the level is cut into, and go away with their floor") {
    const auto ways = make();
    const PieceHandle floor = ways->add_piece(box({-40.0f, -0.5f, -4.0f}, {40.0f, 0.0f, 4.0f}));
    ways->finish();
    std::vector<Vec3> corners;
    CHECK(ways->find_path(0, {-38.0f, 0.0f, 0.0f}, {38.0f, 0.0f, 1.0f}, corners) == Found::Whole);
    CHECK(length_of({-38.0f, 0.0f, 0.0f}, corners) == doctest::Approx(76.0f).epsilon(0.01));
    std::vector<Vec3> edges;
    ways->outline(0, edges);
    CHECK(edges.size() >= 16);
    CHECK(edges.size() % 2 == 0);
    ways->remove_piece(floor);
    ways->finish();
    CHECK(ways->find_path(0, {-38.0f, 0.0f, 0.0f}, {38.0f, 0.0f, 1.0f}, corners) == Found::Nothing);
    CHECK(corners.empty());
    ways->outline(0, edges);
    CHECK(edges.empty());
}

TEST_CASE("The nearest place and random ones can be stood on") {
    const auto ways = make();
    add_room(*ways);
    ways->finish();
    // Inside the wall.
    const auto beside = ways->nearest(0, {0.0f, 0.0f, 0.0f}, 1.0f);
    REQUIRE(beside.has_value());
    CHECK(std::abs(beside->x) > 0.5f);
    CHECK_FALSE(ways->nearest(0, {0.0f, 0.0f, 50.0f}, 2.0f).has_value());
    bool differ = false;
    const auto first = ways->random_place(0, {-6.0f, 0.0f, 0.0f}, 3.0f, 1);
    REQUIRE(first.has_value());
    CHECK(*first == *ways->random_place(0, {-6.0f, 0.0f, 0.0f}, 3.0f, 1));
    for (std::uint32_t seed = 1; seed < 20; ++seed) {
        const auto place = ways->random_place(0, {-6.0f, 0.0f, 0.0f}, 3.0f, seed);
        REQUIRE(place.has_value());
        CHECK(place->x < -0.5f);
        differ = differ || core::length(*place - *first) > 0.5f;
    }
    CHECK(differ);
}

TEST_CASE("Two who walk toward each other step aside") {
    const auto ways = make();
    ways->add_piece(box({-10.0f, -0.5f, -5.0f}, {10.0f, 0.0f, 5.0f}));
    ways->finish();
    std::vector<Mover> movers(2);
    movers[0].position = {-3.0f, 0.0f, 0.0f};
    movers[1].position = {3.0f, 0.0f, 0.05f};
    float nearest = 100.0f;
    for (int i = 0; i < 240; ++i) {
        movers[0].wanted = {1.5f, 0.0f, 0.0f};
        movers[1].wanted = {-1.5f, 0.0f, 0.0f};
        ways->steer(movers);
        for (Mover& mover : movers) {
            mover.velocity = mover.wanted;
            mover.position = mover.position + mover.velocity * (1.0f / 60.0f);
        }
        nearest = std::min(nearest, core::length(movers[0].position - movers[1].position));
    }
    CHECK(nearest > 0.55f);
    CHECK(movers[0].position.x > 1.0f);
    CHECK(movers[1].position.x < -1.0f);

    // One that doesn't steer goes on as it likes.
    movers[0].steers = false;
    movers[0].wanted = {1.0f, 0.0f, 0.0f};
    ways->steer(movers);
    CHECK(movers[0].wanted == Vec3{1.0f, 0.0f, 0.0f});
}

TEST_CASE("Mistakes are refused") {
    CHECK_FALSE(create("[navigation.recast]\ncell = 0").has_value());
    CHECK_FALSE(create("[navigation.recast]\ntile = \"big\"").has_value());
    const auto ways = std::move(create().value().instance);
    CHECK_FALSE(ways->set_kinds({}).has_value());
    const std::vector<WalkerKind> flat{WalkerKind{.name = "flat", .height = 0.2f}};
    CHECK_FALSE(ways->set_kinds(flat).has_value());
    const std::vector<WalkerKind> person{WalkerKind{.name = "person"}};
    REQUIRE(ways->set_kinds(person).has_value());
    CHECK_FALSE(ways->set_kinds(person).has_value());
    // Left out, as nothing about them makes sense.
    CHECK_FALSE(ways->add_piece({}).is_valid());
    CHECK_FALSE(ways->add_piece({.vertices = {Vec3{}}, .indices = {0, 1, 2}}).is_valid());
    CHECK_FALSE(ways->add_piece(box({-9e4f, 0.0f, -9e4f}, {9e4f, 1.0f, 9e4f})).is_valid());
}
