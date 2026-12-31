#include "dream/runtime/navigation.h"

#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_platform.h"
#include "shape_surface.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <numbers>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;

namespace {

struct FakeWays {
    std::map<std::uint32_t, navigation::Surface> pieces;
    std::vector<navigation::WalkerKind> kinds;
    navigation::Found found = navigation::Found::Whole;
    // On the way to every place.
    std::vector<Vec3> between;
    std::uint64_t version = 1;
    int asked = 0;
    int finished = 0;
    std::vector<navigation::Mover> movers;
};

class FakeNavigation final : public navigation::Navigation {
public:
    explicit FakeNavigation(FakeWays& ways) : m_ways(ways) {}

    core::Result<void> set_kinds(std::span<const navigation::WalkerKind> kinds) override {
        m_ways.kinds.assign(kinds.begin(), kinds.end());
        return navigation::validate(kinds);
    }
    navigation::PieceHandle add_piece(navigation::Surface surface) override {
        const navigation::PieceHandle handle{.index = m_next++, .generation = 1};
        m_ways.pieces[handle.index] = std::move(surface);
        return handle;
    }
    void remove_piece(navigation::PieceHandle piece) override {
        m_ways.pieces.erase(piece.index);
    }
    void update() override {}
    void finish() override {
        ++m_ways.finished;
    }
    std::uint64_t version() const override {
        return m_ways.version;
    }
    std::optional<Vec3> nearest(std::uint32_t, Vec3 point, float) const override {
        return point;
    }
    navigation::Found find_path(std::uint32_t, Vec3 from, Vec3 to,
                                std::vector<Vec3>& corners) const override {
        ++m_ways.asked;
        corners.clear();
        if (m_ways.found != navigation::Found::Nothing) {
            corners.push_back(from);
            corners.insert(corners.end(), m_ways.between.begin(), m_ways.between.end());
            corners.push_back(to);
        }
        return m_ways.found;
    }
    std::optional<Vec3> random_place(std::uint32_t, Vec3 around, float,
                                     std::uint32_t) const override {
        return around;
    }
    void steer(std::span<navigation::Mover> movers) const override {
        m_ways.movers.assign(movers.begin(), movers.end());
    }

private:
    FakeWays& m_ways;
    std::uint32_t m_next = 1;
};

struct Fixture {
    FakeState platform;
    FakeWays ways;
    core::Config config;
    App app;
    runtime::Navigation navigation;
    World world;

    explicit Fixture(const char* settings = "")
        : config(core::Config::parse(settings).value()),
          app(std::make_unique<FakePlatform>(platform), config) {}

    void start() {
        REQUIRE(navigation.initialize(app, std::make_unique<FakeNavigation>(ways)).has_value());
    }
    Entity add_wall(Vec3 position, std::uint32_t layers = 1) {
        const Entity wall = world.create_entity();
        world.registry().emplace_or_replace<Transform>(wall, Transform{.position = position});
        world.registry().emplace<RigidBody3D>(
            wall, RigidBody3D{.desc = {.shape = physics3d::BoxShape{{1.0f, 1.0f, 1.0f}},
                                       .motion = physics3d::MotionType::Static,
                                       .layers = layers}});
        return wall;
    }
    Entity add_walker(Vec3 position) {
        const Entity walker = world.create_entity();
        world.registry().emplace_or_replace<Transform>(walker, Transform{.position = position});
        world.registry().emplace<Character3D>(walker);
        world.registry().emplace<Navigator>(walker);
        return walker;
    }
    Navigator& navigator(Entity walker) {
        return world.registry().get<Navigator>(walker);
    }
    Vec3 position(Entity walker) {
        return world.registry().get<Transform>(walker).position;
    }
    // Characters go where they are told, unless they are `held`.
    void go(float seconds, bool held = false) {
        constexpr float k_frame = 1.0f / 60.0f;
        for (float at = 0.0f; at < seconds; at += k_frame) {
            world.update_transforms();
            navigation.update(world, k_frame);
            for (const auto [entity, character, transform] :
                 world.registry().view<Character3D, Transform>().each()) {
                character.velocity = held ? Vec3{} : character.walk;
                transform.position += character.velocity * k_frame;
            }
        }
    }
};

// Whether every face looks away from the middle, and there is no hole.
bool closed(const navigation::Surface& surface, Vec3 middle) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    for (std::size_t i = 0; i < surface.indices.size(); i += 3) {
        const std::uint32_t* const at = &surface.indices[i];
        const Vec3 a = surface.vertices[at[0]];
        const Vec3 b = surface.vertices[at[1]];
        const Vec3 c = surface.vertices[at[2]];
        if (core::dot(core::cross(b - a, c - a), a - middle) <= 0.0f) {
            return false;
        }
        for (std::size_t k = 0; k < 3; ++k) {
            ++edges[{at[k], at[(k + 1) % 3]}];
        }
    }
    return !edges.empty() && std::ranges::all_of(edges, [&](const auto& edge) {
        const auto other = edges.find({edge.first.second, edge.first.first});
        return edge.second == 1 && other != edges.end() && other->second == 1;
    });
}

} // namespace

TEST_CASE("surface_of closes every kind of shape around its middle") {
    const Vec3 at{3.0f, 1.0f, -2.0f};
    const core::Quat turn = core::quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.4f);
    CHECK(closed(surface_of(physics3d::BoxShape{{1.0f, 2.0f, 3.0f}}, at, turn), at));
    CHECK(closed(surface_of(physics3d::SphereShape{0.7f}, at, turn), at));
    CHECK(closed(surface_of(physics3d::CapsuleShape{0.3f, 0.6f}, at, turn), at));
    // A box's corners, one of them twice, and points inside and on its sides.
    auto points = std::make_shared<std::vector<Vec3>>();
    for (int i = 0; i < 27; ++i) {
        points->push_back({static_cast<float>(i % 3) - 1.0f, static_cast<float>(i / 3 % 3) - 1.0f,
                           static_cast<float>(i / 9) - 1.0f});
    }
    points->push_back({1.0f, 1.0f, 1.0f});
    const navigation::Surface hull = surface_of(physics3d::ConvexShape{points}, at, turn);
    CHECK(closed(hull, at));
    CHECK(hull.indices.size() >= 36);
}

TEST_CASE_FIXTURE(Fixture, "Navigation keeps the level's pieces as static bodies come and go") {
    start();
    const Entity wall = add_wall({5.0f, 0.0f, 0.0f});
    const Entity crate = add_wall({0.0f, 0.0f, 0.0f});
    world.registry().get<RigidBody3D>(crate).desc.motion = physics3d::MotionType::Dynamic;
    const Entity zone = add_wall({0.0f, 0.0f, 0.0f});
    world.registry().get<RigidBody3D>(zone).desc.is_sensor = true;
    navigation.finish(world);
    REQUIRE(ways.pieces.size() == 1);
    CHECK(ways.finished == 1);
    CHECK(ways.pieces.begin()->first == 1);
    CHECK(ways.pieces.begin()->second.vertices.front().x == 4.0f);

    // It is left alone while it stays, also as its body is made.
    world.registry().get<RigidBody3D>(wall).body = {.index = 4, .generation = 1};
    go(0.1f);
    CHECK(ways.pieces.begin()->first == 1);
    world.registry().get<Transform>(wall).position.x = 7.0f;
    go(0.01f);
    REQUIRE(ways.pieces.size() == 1);
    CHECK(ways.pieces.begin()->second.vertices.front().x == 6.0f);

    world.destroy_entity(wall);
    go(0.01f);
    CHECK(ways.pieces.empty());

    // Another world's level replaces it.
    add_wall({});
    go(0.01f);
    World other;
    navigation.update(other, 0.1f);
    CHECK(ways.pieces.empty());
}

TEST_CASE("Navigation reads its walkers and layers from the settings") {
    Fixture good(R"(
[physics3d]
layers = ["level", "people"]
[navigation]
layers = ["level"]
[navigation.walkers.person]
radius = 0.3
max_slope = 30.0
[navigation.walkers.giant]
radius = 1.0
height = 4.0
)");
    good.start();
    REQUIRE(good.ways.kinds.size() == 2);
    REQUIRE(good.navigation.kind("giant").has_value());
    CHECK(good.ways.kinds[*good.navigation.kind("giant")].height == 4.0f);
    CHECK(good.ways.kinds[*good.navigation.kind("person")].max_slope_radians ==
          doctest::Approx(0.5236f));
    CHECK_FALSE(good.navigation.kind("cat").has_value());
    good.add_wall({}, 1);
    good.add_wall({}, 2);
    good.go(0.01f);
    CHECK(good.ways.pieces.size() == 1);

    Fixture only_default("[navigation]\nlayers = [\"default\"]");
    only_default.start();
    only_default.add_wall({}, 1);
    only_default.add_wall({}, 2);
    only_default.go(0.01f);
    CHECK(only_default.ways.pieces.size() == 1);

    for (const char* const wrong : {"[navigation]\nlayers = [\"moon\"]", "[navigation]\nlayers = 3",
                                    "[navigation.walkers.person]\nwidth = 1.0",
                                    "[navigation.walkers.person]\nradius = 0.0"}) {
        Fixture bad(wrong);
        CHECK_FALSE(bad.navigation.initialize(bad.app, std::make_unique<FakeNavigation>(bad.ways))
                        .has_value());
    }
}

TEST_CASE_FIXTURE(Fixture, "A blocker closes a way where it rests, while it is enabled") {
    start();
    const Entity door = world.create_entity();
    world.registry().emplace_or_replace<Transform>(door, Transform{.position = {2.0f, 0.0f, 0.0f}});
    world.registry().emplace<NavigationBlocker>(door);
    go(0.02f);
    REQUIRE(ways.pieces.size() == 1);
    const std::uint32_t first = ways.pieces.begin()->first;

    // Not made again and again on its way.
    for (int i = 0; i < 10; ++i) {
        world.registry().get<Transform>(door).position.x += 0.1f;
        go(0.01f);
        CHECK(ways.pieces.begin()->first == first);
    }
    go(0.02f);
    REQUIRE(ways.pieces.size() == 1);
    CHECK(ways.pieces.begin()->first != first);
    CHECK(ways.pieces.begin()->second.vertices.front().x == doctest::Approx(2.5f));

    world.registry().get<NavigationBlocker>(door).enabled = false;
    go(0.01f);
    CHECK(ways.pieces.empty());
}

TEST_CASE_FIXTURE(Fixture, "A Navigator walks around the corners, turns there and stops") {
    start();
    const Entity walker = add_walker({});
    ways.between = {{0.0f, 0.0f, -2.0f}};
    go(0.1f);
    CHECK(navigator(walker).state == Navigator::State::Idle);
    CHECK(ways.asked == 0);

    navigator(walker).go_to({3.0f, 0.0f, -2.0f});
    go(1.0f);
    CHECK(navigator(walker).state == Navigator::State::Walking);
    // Down the first part of the way, though the goal is to the side.
    CHECK(std::abs(position(walker).x) < 0.01f);
    CHECK(position(walker).z == doctest::Approx(-1.5f).epsilon(0.05));
    go(4.0f);
    CHECK(navigator(walker).state == Navigator::State::Arrived);
    CHECK(core::length(position(walker) - Vec3{3.0f, 0.0f, -2.0f}) <= 0.31f);
    CHECK(ways.asked == 1);
    // It looks along +X, where it walked to.
    const Vec3 forward =
        core::rotate(world.registry().get<Transform>(walker).rotation, Vec3{0.0f, 0.0f, -1.0f});
    CHECK(forward.x > 0.99f);

    // It leaves the character to the game once stopped.
    navigator(walker).stop();
    go(0.02f);
    world.registry().get<Character3D>(walker).walk = {0.0f, 0.0f, 1.0f};
    go(0.02f);
    CHECK(world.registry().get<Character3D>(walker).walk.z == 1.0f);
}

TEST_CASE_FIXTURE(Fixture, "A Navigator looks for another way as its goal or the level changes") {
    start();
    const Entity walker = add_walker({});
    navigator(walker).go_to({20.0f, 0.0f, 0.0f});
    go(0.5f);
    CHECK(ways.asked == 1);
    // A little is nothing.
    navigator(walker).go_to({20.1f, 0.0f, 0.0f});
    go(0.5f);
    CHECK(ways.asked == 1);
    navigator(walker).go_to({0.0f, 0.0f, 20.0f});
    go(0.5f);
    CHECK(ways.asked == 2);
    ++ways.version;
    go(0.5f);
    CHECK(ways.asked == 3);
    // Someone who runs is not followed with a search each frame.
    for (int i = 0; i < 60; ++i) {
        navigator(walker).go_to({0.0f, 0.0f, 20.0f + static_cast<float>(i)});
        go(0.01f);
    }
    CHECK(ways.asked < 10);
}

TEST_CASE_FIXTURE(Fixture, "A Navigator that can't get there is blocked, and tries again") {
    start();
    const Entity walker = add_walker({});
    ways.found = navigation::Found::Nothing;
    navigator(walker).go_to({4.0f, 0.0f, 0.0f});
    go(0.1f);
    CHECK(navigator(walker).state == Navigator::State::Blocked);
    CHECK(core::length(position(walker)) == 0.0f);
    ways.found = navigation::Found::Whole;
    go(1.0f);
    CHECK(navigator(walker).state == Navigator::State::Walking);

    // Something that isn't part of the level holds it.
    bool blocked = false;
    for (int i = 0; i < 40; ++i) {
        go(0.1f, true);
        blocked = blocked || navigator(walker).state == Navigator::State::Blocked;
    }
    CHECK(blocked);
    go(6.0f);
    CHECK(navigator(walker).state == Navigator::State::Arrived);
}

TEST_CASE_FIXTURE(Fixture, "Characters without a Navigator are gone around, not steered") {
    start();
    const Entity walker = add_walker({});
    const Entity player = add_walker({2.0f, 0.0f, 0.0f});
    world.registry().remove<Navigator>(player);
    navigator(walker).go_to({4.0f, 0.0f, 0.0f});
    go(0.01f);
    REQUIRE(ways.movers.size() == 2);
    CHECK(std::ranges::count(ways.movers, true, &navigation::Mover::steers) == 1);
}

TEST_CASE_FIXTURE(Fixture, "Navigation reads navigators and blockers from scenes") {
    start();
    auto loaded = app.scenes().parse(R"(
[entities.guard.transform]
[entities.guard.navigator]
kind = "default"
speed = 2.5
turn_speed = 180.0
reach = 0.5
[entities.door.transform]
[entities.door.navigation_blocker]
half_extents = [1.0, 2.0, 0.1]
offset = [0.0, 2.0, 0.0]
enabled = false
)");
    REQUIRE(loaded.has_value());
    const Registry& registry = loaded.value()->registry();
    const auto& guard = registry.get<Navigator>(loaded.value()->find("guard"));
    CHECK(guard.speed == 2.5f);
    CHECK(guard.reach == 0.5f);
    CHECK(guard.turn_speed_radians == doctest::Approx(std::numbers::pi_v<float>));
    const auto& door = registry.get<NavigationBlocker>(loaded.value()->find("door"));
    CHECK(door.half_extents.y == 2.0f);
    CHECK_FALSE(door.enabled);

    for (const char* const wrong :
         {"navigator]\nkind = \"cat\"", "navigator]\nspeed = -1.0", "navigator]\nreach = 0.0",
          "navigator]\nfly = true", "navigation_blocker]\nhalf_extents = [0.0, 1.0, 1.0]"}) {
        CHECK_FALSE(app.scenes().parse(std::string("[entities.a.") + wrong).has_value());
    }
}
