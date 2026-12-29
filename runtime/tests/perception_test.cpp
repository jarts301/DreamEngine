#include "dream/runtime/perception.h"

#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_physics.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <format>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;

namespace {

struct FakeMinds {
    std::vector<perception::Watcher> watchers;
    std::vector<perception::Subject> subjects;
    std::vector<Vec3> points;
    std::vector<perception::Noise> noises;
    std::vector<perception::Awareness> known;
    std::vector<std::string> calls;
    bool clear = true;
};

// Notes what it is given, and asks once whether the way from each watcher to each subject is clear.
class FakePerception final : public perception::Perception {
public:
    explicit FakePerception(FakeMinds& minds) : m_minds(minds) {}

    void update(float, std::span<const perception::Watcher> watchers,
                std::span<const perception::Subject> subjects,
                std::span<const perception::Noise> noises, perception::Sight& sight) override {
        m_minds.calls.emplace_back("update");
        m_minds.watchers.assign(watchers.begin(), watchers.end());
        m_minds.subjects.assign(subjects.begin(), subjects.end());
        m_minds.noises.assign(noises.begin(), noises.end());
        m_minds.points.clear();
        for (const perception::Subject& subject : subjects) {
            m_minds.points.insert(m_minds.points.end(), subject.points.begin(),
                                  subject.points.end());
            for (const perception::Watcher& watcher : watchers) {
                m_minds.clear =
                    sight.clear(watcher.id, watcher.eyes, subject.points.front(), subject.id);
            }
        }
    }
    std::span<const perception::Awareness> known(std::uint64_t) const override {
        return m_minds.known;
    }
    void tell(std::uint64_t watcher, std::uint64_t subject, Vec3) override {
        m_minds.calls.push_back(std::format("tell {} {}", watcher, subject));
    }
    void forget(std::uint64_t watcher) override {
        m_minds.calls.push_back(std::format("forget {}", watcher));
    }

private:
    FakeMinds& m_minds;
};

struct Fixture {
    FakeState platform;
    FakeMinds minds;
    core::Config config = core::Config::parse(R"(
[perception]
groups = ["heroes", "monsters"]
)")
                              .value();
    App app{std::make_unique<FakePlatform>(platform), config};
    runtime::Perception perception;

    Fixture() {
        REQUIRE(perception.initialize(app, std::make_unique<FakePerception>(minds)).has_value());
    }
    std::unique_ptr<World> load(const char* scene) {
        auto loaded = app.scenes().parse(scene);
        REQUIRE(loaded.has_value());
        return std::move(loaded).value();
    }
};

constexpr const char* k_scene = R"(
[entities.hero.transform]
position = [0.0, 0.0, -5.0]
[entities.hero.noticeable]
groups = ["heroes"]
points = [0.0, 1.0, 0.0, 0.0, 0.5, 0.0]
visible = 0.5
[entities.guard.transform]
rotation = [0.0, 90.0, 0.0]
[entities.guard.watcher]
looks_for = ["heroes"]
eyes = [0.0, 1.5, 0.0]
sight = 20.0
angle = 90.0
close = 2.0
hearing = 0.5
notice_seconds = 1.0
forget_seconds = 3.0
[entities.sleeper.transform]
[entities.sleeper.watcher]
enabled = false
)";

} // namespace

TEST_CASE_FIXTURE(Fixture, "Perception looks from the watchers' eyes at those who can be noticed") {
    const auto world = load(k_scene);
    world->update_transforms();
    perception.update(*world, 0.1f);
    REQUIRE(minds.watchers.size() == 1);
    const perception::Watcher& guard = minds.watchers.front();
    CHECK(guard.eyes.y == doctest::Approx(1.5f));
    // A quarter to the left of -Z.
    CHECK(guard.forward.x == doctest::Approx(-1.0f));
    CHECK(guard.groups == 1);
    CHECK(guard.senses.sight == 20.0f);
    CHECK(guard.senses.close == 2.0f);
    CHECK(guard.senses.hearing == 0.5f);
    CHECK(guard.senses.forget_seconds == 3.0f);
    REQUIRE(minds.subjects.size() == 1);
    CHECK(minds.subjects.front().visible == 0.5f);
    REQUIRE(minds.points.size() == 2);
    CHECK(minds.points[1].y == doctest::Approx(0.5f));
    CHECK(minds.points[1].z == doctest::Approx(-5.0f));
    CHECK(guard.id != 0);
    CHECK(minds.subjects.front().id != 0);
}

TEST_CASE_FIXTURE(Fixture, "Perception gives each noise to one update, with who made it") {
    const auto world = load(k_scene);
    world->update_transforms();
    const Entity hero = world->find("hero");
    perception.make_noise({1.0f, 0.0f, 0.0f}, 8.0f, hero);
    perception.make_noise({2.0f, 0.0f, 0.0f}, 6.0f);
    perception.make_noise({3.0f, 0.0f, 0.0f}, 0.0f);
    perception.update(*world, 0.1f);
    REQUIRE(minds.noises.size() == 2);
    CHECK(minds.noises[0].subject == minds.subjects.front().id);
    CHECK(minds.noises[0].groups == 1);
    CHECK(minds.noises[1].subject == 0);
    perception.update(*world, 0.1f);
    CHECK(minds.noises.empty());
}

TEST_CASE_FIXTURE(Fixture, "Perception answers with entities") {
    const auto world = load(k_scene);
    world->update_transforms();
    perception.update(*world, 0.1f);
    const Entity guard = world->find("guard");
    CHECK_FALSE(perception.surest(guard).has_value());
    minds.known = {{.subject = minds.subjects.front().id, .level = 1.0f, .noticed = true},
                   {.subject = 0, .level = 0.4f, .hears = true, .position = {9.0f, 0.0f, 0.0f}}};
    const std::vector<runtime::Awareness> known = perception.known(guard);
    REQUIRE(known.size() == 2);
    CHECK(known[0].entity == world->find("hero"));
    CHECK(known[0].noticed);
    CHECK(known[1].entity == k_no_entity);
    CHECK(known[1].position.x == 9.0f);
    CHECK(perception.surest(guard)->noticed);

    minds.calls.clear();
    perception.tell(guard, world->find("hero"), {});
    perception.forget(guard);
    const auto id = minds.watchers.front().id;
    CHECK(minds.calls ==
          std::vector<std::string>{std::format("tell {} {}", id, minds.subjects.front().id),
                                   std::format("forget {}", id)});
}

TEST_CASE_FIXTURE(Fixture, "Perception forgets everyone in another world") {
    const auto first = load(k_scene);
    first->update_transforms();
    perception.update(*first, 0.1f);
    perception.update(*first, 0.1f);
    minds.calls.clear();
    const auto second = load(k_scene);
    second->update_transforms();
    // Once with nobody, so that the module forgets, and once with those of the new world.
    perception.update(*second, 0.1f);
    CHECK(minds.calls.size() == 2);
    CHECK(minds.watchers.size() == 1);
}

TEST_CASE_FIXTURE(Fixture, "Walls hide what is behind them, and nobody hides themselves") {
    FakePhysics3DState state;
    Physics3D physics;
    REQUIRE(physics.initialize(app, std::make_unique<FakePhysics3D>(state)).has_value());
    const auto world = load(k_scene);
    Registry& registry = world->registry();
    const Entity wall = world->create_entity();
    registry.emplace_or_replace<Transform>(wall);
    registry.emplace<RigidBody3D>(wall);
    const Entity hero = world->find("hero");
    registry.emplace<RigidBody3D>(hero);
    physics.attach(world.get());
    physics.step(0.01f);
    world->update_transforms();

    perception.stop_at_walls(&physics, 4);
    perception.update(*world, 0.1f);
    CHECK(minds.clear);
    state.ray_hit =
        physics3d::RayHit{.body = registry.get<RigidBody3D>(wall).body, .distance = 2.0f};
    perception.update(*world, 0.1f);
    CHECK_FALSE(minds.clear);
    CHECK(state.filter.layers == 4);
    state.ray_hit->body = registry.get<RigidBody3D>(hero).body;
    perception.update(*world, 0.1f);
    CHECK(minds.clear);

    state.ray_hit->body = registry.get<RigidBody3D>(wall).body;
    perception.stop_at_walls(nullptr);
    perception.update(*world, 0.1f);
    CHECK(minds.clear);
    physics.attach(nullptr);
}

TEST_CASE_FIXTURE(Fixture, "Perception says what is wrong in a scene") {
    for (const char* const wrong :
         {"watcher]\nlooks_for = [\"cats\"]", "watcher]\nsight = -1.0", "watcher]\nangle = 400.0",
          "watcher]\nsmell = 1.0", "noticeable]\npoints = [1.0, 2.0]", "noticeable]\npoints = []",
          "noticeable]\nvisible = -0.5"}) {
        CAPTURE(std::string(wrong));
        CHECK_FALSE(app.scenes().parse(std::string("[entities.a.") + wrong).has_value());
    }
}
