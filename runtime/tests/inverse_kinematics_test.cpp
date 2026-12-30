#include "dream/runtime/inverse_kinematics.h"

#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_physics.h"
#include "fake_platform.h"
#include "posed_animation.h"

#include <doctest/doctest.h>

#include <memory>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

struct Asked {
    std::vector<inverse_kinematics::ReachGoal> reaches;
    std::vector<inverse_kinematics::AimGoal> aims;
    std::vector<inverse_kinematics::AimJoint> joints;
    std::vector<core::Mat4> pose;
};

class FakeKinematics final : public inverse_kinematics::InverseKinematics {
public:
    explicit FakeKinematics(Asked& asked) : m_asked(asked) {}
    void reach(std::span<const std::int32_t>, const inverse_kinematics::ReachGoal& goal,
               std::span<core::Mat4> pose) const override {
        m_asked.reaches.push_back(goal);
        m_asked.pose.assign(pose.begin(), pose.end());
    }
    void aim(std::span<const std::int32_t>, const inverse_kinematics::AimGoal& goal,
             std::span<core::Mat4>) const override {
        m_asked.aims.push_back(goal);
        m_asked.joints.assign(goal.joints.begin(), goal.joints.end());
    }

private:
    Asked& m_asked;
};

struct Fixture {
    FakeState platform;
    FakeDeviceState device_state;
    FakePhysics3DState physics_state;
    std::vector<core::Mat4> pose;
    Asked asked;
    const core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config,
            std::make_unique<FakeDevice>(device_state)};
    Physics3D physics;
    Animation animation;
    runtime::InverseKinematics kinematics;
    World world;
    Entity entity = world.create_entity();

    Fixture() {
        REQUIRE(
            physics.initialize(app, std::make_unique<FakePhysics3D>(physics_state)).has_value());
        REQUIRE(animation.initialize(app, std::make_unique<PosedAnimation>(pose)).has_value());
        REQUIRE(kinematics.initialize(app, animation, std::make_unique<FakeKinematics>(asked))
                    .has_value());
        kinematics.set_physics(&physics);
        world.registry().emplace<MeshRenderer>(entity, body_model(*app.device(), pose));
        world.registry().emplace<Animator>(entity);
    }
    Registry& registry() {
        return world.registry();
    }
    void update(float seconds = 0.1f) {
        asked.reaches.clear();
        asked.aims.clear();
        animation.update(world, seconds);
    }
    // What is under the feet, `height` over the world's middle.
    void ground(float height, Vec3 normal = {0.0f, 1.0f, 0.0f}) {
        physics_state.ray_hit =
            physics3d::RayHit{.point = {0.0f, height, 0.0f}, .normal = normal, .distance = 0.5f};
    }
};

TEST_CASE("Legs put feet on the ground under them, and lower the hips to reach it") {
    Fixture f;
    f.registry().get<Transform>(f.entity).position = {4.0f, 2.0f, 0.0f};
    auto& legs = f.registry().emplace<Legs>(f.entity);
    legs.joints = {"thigh", "shin", "foot"};
    f.ground(1.8f);
    f.update();
    REQUIRE(f.asked.reaches.size() == 1);
    const inverse_kinematics::ReachGoal& goal = f.asked.reaches[0];
    CHECK(goal.limb.upper == 1);
    CHECK(goal.limb.end == 3);
    // At once the first time, in the model's space.
    CHECK(goal.target.y == Approx(-0.1f));
    CHECK(legs.hips_moved == Approx(-0.2f));
    CHECK(f.asked.pose[0].columns[3].y == Approx(0.8f));
    CHECK(f.asked.pose[4].columns[3].y == Approx(1.4f));
    CHECK(f.physics_state.filter.layers == ~(1u << 31));

    // Higher ground takes a little while.
    f.ground(2.2f);
    f.update(0.02f);
    CHECK(legs.feet[0].rise > -0.2f);
    CHECK(legs.feet[0].rise < 0.1f);
    f.update(5.0f);
    CHECK(legs.feet[0].rise == Approx(0.2f).epsilon(0.01));

    // Nothing under it leaves the foot as its clip has it.
    f.physics_state.ray_hit.reset();
    f.update(5.0f);
    CHECK_FALSE(legs.feet[0].found);
    CHECK(f.asked.reaches.at(0).target.y == Approx(0.1f).epsilon(0.01));
}

TEST_CASE("Legs lay a foot on a slope, as far as it may tilt, unless it is lifted") {
    Fixture f;
    auto& legs = f.registry().emplace<Legs>(f.entity);
    legs.joints = {"thigh", "shin", "foot"};
    const auto slope = [](float degrees) {
        return core::rotate(
            core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees * core::k_pi / 180),
            {0.0f, 1.0f, 0.0f});
    };
    const auto tilt = [&] {
        const core::Quat turn = f.asked.reaches.at(0).turn;
        return 2.0f * std::acos(std::min(turn.w, 1.0f)) * 180.0f / core::k_pi;
    };
    f.ground(0.0f, slope(20.0f));
    f.update();
    CHECK(tilt() == Approx(20.0f).epsilon(0.01));
    // Its ankle stands along the slope, and not straight up from it.
    CHECK(f.asked.reaches[0].target.z ==
          Approx(0.1f * std::sin(20.0f * core::k_pi / 180)).epsilon(0.01));
    f.ground(0.0f, slope(60.0f));
    f.update(5.0f);
    CHECK(tilt() == Approx(35.0f).epsilon(0.01));
    // Half a step up, it is on its way.
    f.pose[3] = core::translation({0.0f, 0.4f, 0.0f});
    f.update();
    CHECK(tilt() == Approx(0.0f));
}

TEST_CASE("Legs are left to the clips in the air, but not for the moment that a step takes") {
    Fixture f;
    const Entity walker = f.world.create_entity();
    REQUIRE(f.world.set_parent(f.entity, walker).has_value());
    auto& character = f.registry().emplace<Character3D>(walker);
    auto& legs = f.registry().emplace<Legs>(f.entity);
    legs.joints = {"thigh", "shin", "foot"};
    f.ground(-0.1f);
    using Ground = physics3d::CharacterState::Ground;
    character.ground = Ground::Standing;
    f.update();
    CHECK(legs.weight == 1.0f);
    character.ground = Ground::InAir;
    f.update(0.1f);
    CHECK(legs.weight == Approx(1.0f));
    f.update(0.2f);
    f.update(5.0f);
    CHECK(legs.weight == Approx(0.0f));
    CHECK(f.asked.reaches.empty());

    // A jump lets go at once.
    character.ground = Ground::Standing;
    f.update(5.0f);
    character.ground = Ground::InAir;
    character.velocity.y = 4.0f;
    f.update(0.1f);
    CHECK(legs.weight < 0.5f);
}

TEST_CASE("Look at turns toward a target, as far as it may") {
    Fixture f;
    // The entity faces the other way, so what is behind it in the world is before it.
    f.registry().get<Transform>(f.entity) = {
        .position = {0.0f, 1.0f, 0.0f},
        .rotation = core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, core::k_pi)};
    const Entity lamp = f.world.create_entity();
    auto& look = f.registry().emplace<LookAt>(f.entity);
    look.joints = {"hips", "head"};
    look.target = lamp;
    look.eyes = {};
    const auto put = [&](Vec3 at) { f.registry().get<Transform>(lamp).position = at; };
    put({0.0f, 2.6f, -3.0f});
    f.update();
    REQUIRE(f.asked.aims.size() == 1);
    CHECK(f.asked.joints[0].joint == 0);
    CHECK(f.asked.joints[1].joint == 4);
    CHECK(f.asked.joints[1].share == Approx(0.5f));
    CHECK(f.asked.aims[0].to.z == Approx(1.0f));
    CHECK(f.asked.aims[0].weight == 1.0f);

    // Aside, it goes there by and by, up to its most.
    put({-3.0f, 2.6f, 0.0f});
    f.update(0.05f);
    CHECK(f.asked.aims[0].to.x > 0.05f);
    CHECK(f.asked.aims[0].to.x < 0.6f);
    f.update(9.0f);
    CHECK(f.asked.aims[0].to.x == Approx(std::sin(70.0f * core::k_pi / 180)).epsilon(0.01));
    // Behind, it gives up, and turns back.
    put({0.0f, 2.6f, 3.0f});
    f.update(9.0f);
    CHECK(f.asked.aims.empty());

    // Its clips' own turn of the head is where it goes from.
    put({0.0f, 2.6f, -3.0f});
    f.pose[4] = f.pose[4] * core::rotation(core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.5f));
    f.update(9.0f);
    CHECK(f.asked.aims.at(0).from.x == Approx(std::sin(0.5f)));
    // A target that is gone is none.
    f.world.destroy_entity(lamp);
    f.update(9.0f);
    CHECK(f.asked.aims.empty());
}

TEST_CASE("Legs and look at name joints that must be there") {
    Fixture f;
    auto& legs = f.registry().emplace<Legs>(f.entity);
    legs.joints = {"thigh", "shin", "paw"};
    auto& look = f.registry().emplace<LookAt>(f.entity);
    look.joints = {"snout"};
    f.ground(0.0f);
    f.update();
    CHECK(legs.failed);
    CHECK(look.failed);
    CHECK(f.asked.reaches.empty());
}

TEST_CASE("Scenes give legs and something to look at") {
    Fixture f;
    const auto loaded = f.app.scenes().parse(R"(
[entities.lamp.transform]
position = [1.0, 0.0, 0.0]
[entities.hero.legs]
joints = ["thigh", "shin", "foot"]
tilt = 20.0
[entities.hero.look_at]
joints = ["chest", "head"]
shares = [0.2, 0.8]
target = "lamp"
most = 50.0
)");
    REQUIRE(loaded.has_value());
    World& scene = *loaded.value();
    const Entity hero = scene.find("hero");
    CHECK(scene.registry().get<Legs>(hero).tilt == 20.0f);
    CHECK(scene.registry().get<LookAt>(hero).target == scene.find("lamp"));
    CHECK(scene.registry().get<LookAt>(hero).shares.at(1) == Approx(0.8f));

    for (const char* const wrong :
         {"[entities.a.legs]", "[entities.a.legs]\njoints = [\"a\", \"b\"]",
          "[entities.a.legs]\njoints = [\"a\", \"b\", \"c\"]\nspeed = 0.0", "[entities.a.look_at]",
          "[entities.a.look_at]\njoints = [\"a\"]\nshares = [1.0, 2.0]",
          "[entities.a.look_at]\njoints = [\"a\"]\ntarget = \"nobody\"",
          "[entities.a.look_at]\njoints = [\"a\"]\nmost = 120.0"}) {
        CAPTURE(wrong);
        CHECK_FALSE(f.app.scenes().parse(wrong).has_value());
    }
}

} // namespace
