#include "dream/runtime/hits.h"

#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_physics.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

struct FakeHitsState {
    std::vector<hit_detection::Strike> strikes;
    std::vector<hit_detection::Target> targets;
    int calls = 0;
};

// Every strike hits every target of another's, in the order given.
class FakeHits final : public hit_detection::HitDetection {
public:
    explicit FakeHits(FakeHitsState& state) : m_state(state) {}
    void find(std::span<const hit_detection::Strike> strikes,
              std::span<const hit_detection::Target> targets,
              std::vector<hit_detection::Hit>& hits) override {
        m_state.strikes.assign(strikes.begin(), strikes.end());
        m_state.targets.assign(targets.begin(), targets.end());
        ++m_state.calls;
        hits.clear();
        for (std::uint32_t s = 0; s < strikes.size(); ++s) {
            for (std::uint32_t t = 0; t < targets.size(); ++t) {
                if (strikes[s].owner != targets[t].owner) {
                    hits.push_back({.strike = s, .target = t, .point = targets[t].shape.now.a});
                }
            }
        }
    }

private:
    FakeHitsState& m_state;
};

struct Fight {
    FakeState platform;
    const core::Config config =
        core::Config::parse("[hit_detection]\ngroups = [\"players\", \"enemies\"]").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    FakeHitsState state;
    Hits hits;
    World world;
    Registry& registry = world.registry();
    Entity hero = world.create_entity();
    Entity sword = child(hero);
    Entity enemy = world.create_entity();
    Entity head = child(enemy);
    Entity chest = child(enemy);

    Fight() {
        REQUIRE(hits.initialize(app, std::make_unique<FakeHits>(state)).has_value());
        registry.emplace<Weapon>(sword, Weapon{.to = {0.0f, 1.0f, 0.0f}, .radius = 0.1f});
        registry.emplace<HurtBox>(head, HurtBox{.part = "head"});
        registry.emplace<HurtBox>(chest, HurtBox{.part = "chest"});
        registry.get<Transform>(enemy).position = {0.0f, 0.0f, 5.0f};
        update();
    }
    Entity child(Entity of) {
        const Entity entity = world.create_entity();
        REQUIRE(world.set_parent(entity, of).has_value());
        return entity;
    }
    std::span<const WeaponHit> update() {
        world.update_transforms();
        return hits.update(world);
    }
    Weapon& weapon() {
        return registry.get<Weapon>(sword);
    }
};

} // namespace

TEST_CASE_FIXTURE(Fight, "Hits looks at weapons only while they swing, from where they were") {
    CHECK(state.calls == 0);
    registry.get<Transform>(hero).position = {2.0f, 0.0f, 0.0f};
    registry.get<Transform>(sword).scale = {2.0f, 2.0f, 2.0f};
    weapon().begin();
    const auto found = update();
    REQUIRE(state.strikes.size() == 1);
    CHECK(state.strikes[0].shape.before.a.x == Approx(0.0f));
    CHECK(state.strikes[0].shape.now.a.x == Approx(2.0f));
    CHECK(state.strikes[0].shape.now.b.y == Approx(2.0f));
    CHECK(state.strikes[0].shape.now.radius == Approx(0.2f));

    // One hit for the enemy, though both its parts were touched.
    REQUIRE(found.size() == 1);
    CHECK(found[0].weapon == sword);
    CHECK(found[0].attacker == hero);
    CHECK(found[0].victim == enemy);
    CHECK(found[0].box != enemy);
    CHECK_FALSE(found[0].part.empty());
    CHECK(found[0].point.z == Approx(5.0f));

    // None again in the same swing, and one more in the next.
    CHECK(update().empty());
    weapon().begin();
    CHECK(update().size() == 1);
}

TEST_CASE_FIXTURE(Fight, "Hits counts a swing that begins and ends in one frame") {
    weapon().begin();
    weapon().end();
    CHECK(update().size() == 1);
    CHECK_FALSE(weapon().swinging);
    CHECK(update().empty());
    CHECK(state.calls == 1);
    // Ending what never began does nothing.
    weapon().end();
    update();
    CHECK(state.calls == 1);
}

TEST_CASE_FIXTURE(Fight, "Hits publishes each hit, and leaves an owner that is given") {
    std::vector<WeaponHit> heard;
    const Subscription listening =
        app.events().subscribe<WeaponHit>([&](const WeaponHit& hit) { heard.push_back(hit); });
    weapon().owner = enemy;
    weapon().begin();
    CHECK(update().empty());
    weapon().owner = k_no_entity;
    CHECK(update().size() == 1);
    app.events().flush();
    REQUIRE(heard.size() == 1);
    CHECK(heard[0].victim == enemy);
}

TEST_CASE_FIXTURE(Fight, "Hits stop at walls, and not at the victim's own body") {
    FakePhysics3DState backend;
    Physics3D physics;
    REQUIRE(physics.initialize(app, std::make_unique<FakePhysics3D>(backend)).has_value());
    const Entity wall = world.create_entity();
    registry.emplace<RigidBody3D>(wall);
    registry.emplace<RigidBody3D>(enemy);
    physics.attach(&world);
    physics.step(0.1f);
    REQUIRE(registry.get<RigidBody3D>(wall).body.is_valid());
    REQUIRE(registry.get<RigidBody3D>(enemy).body.is_valid());
    hits.stop_at_walls(&physics, 4);

    backend.ray_hit = physics3d::RayHit{.body = registry.get<RigidBody3D>(wall).body};
    weapon().begin();
    CHECK(update().empty());
    CHECK(backend.filter.layers == 4);
    // Once the wall is out of the way, the same swing hits.
    backend.ray_hit->body = registry.get<RigidBody3D>(enemy).body;
    CHECK(update().size() == 1);
    physics.attach(nullptr);
}

TEST_CASE_FIXTURE(Fight, "Hits reads weapons and hurt boxes from scenes") {
    const auto load = [&](const std::string& text) { return app.scenes().parse(text); };
    const auto scene = load(R"(
[entities.sword.weapon]
to = [0.0, 1.0, 0.0]
groups = ["enemies"]
[entities.head.hurt_box]
from = [0.0, 0.5, 0.0]
radius = 0.2
part = "head"
)");
    REQUIRE_MESSAGE(scene.has_value(), scene.error().message);
    World& loaded = *scene.value();
    const Weapon& sword_read = loaded.registry().get<Weapon>(loaded.find("sword"));
    CHECK(sword_read.groups == 2);
    CHECK(sword_read.to.y == Approx(1.0f));
    const HurtBox& box = loaded.registry().get<HurtBox>(loaded.find("head"));
    CHECK(box.to.y == Approx(0.5f));
    CHECK(box.part == "head");
    CHECK(box.groups == 1);
    CHECK(hits.groups({"players", "enemies"}).value() == 3);
    CHECK_FALSE(hits.groups({"trees"}).has_value());

    CHECK_FALSE(load("[entities.a.weapon]\ngroups = [\"trees\"]").has_value());
    CHECK_FALSE(load("[entities.a.weapon]\nradius = 0.0").has_value());
    CHECK_FALSE(load("[entities.a.hurt_box]\nname = \"head\"").has_value());

    DebugLines lines;
    Hits::debug_draw(world, lines);
    CHECK_FALSE(lines.empty());
}
