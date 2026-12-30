#include "dream/runtime/ragdolls.h"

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
using core::Mat4;
using core::Vec3;
using doctest::Approx;

namespace {

struct Fallen {
    std::vector<ragdoll::Bone> bones;
    ragdoll::RagdollDesc desc;
    std::vector<Mat4> now;
    std::vector<Mat4> before;
    std::vector<Mat4> pose; // What it poses, in the world.
    std::vector<Vec3> pushes;
    std::vector<physics3d::BodyHandle> bodies{{.index = 900, .generation = 1}};
    bool resting = false;
    int alive = 0;
    int steps = 0;
    float alpha = 0.0f;
    bool fails = false;
};

class FakeRagdoll final : public ragdoll::Ragdoll {
public:
    explicit FakeRagdoll(Fallen& fallen) : m_fallen(fallen) {
        ++m_fallen.alive;
    }
    ~FakeRagdoll() override {
        --m_fallen.alive;
    }
    void stepped(float) override {
        ++m_fallen.steps;
    }
    void pose(float alpha, std::span<Mat4> joints) const override {
        m_fallen.alpha = alpha;
        std::ranges::copy(m_fallen.pose, joints.begin());
    }
    void push(Vec3, Vec3 impulse) override {
        m_fallen.pushes.push_back(impulse);
    }
    bool resting() const override {
        return m_fallen.resting;
    }
    std::span<const physics3d::BodyHandle> bodies() const override {
        return m_fallen.bodies;
    }

private:
    Fallen& m_fallen;
};

class FakeRagdolls final : public ragdoll::Ragdolls {
public:
    explicit FakeRagdolls(Fallen& fallen) : m_fallen(fallen) {}
    core::Result<std::unique_ptr<ragdoll::Ragdoll>> create(physics3d::PhysicsWorld&,
                                                           const ragdoll::RagdollDesc& desc,
                                                           const ragdoll::Start& start) override {
        if (m_fallen.fails) {
            return core::Error{core::ErrorCode::OutOfMemory, "full"};
        }
        m_fallen.desc = desc;
        m_fallen.bones.assign(desc.bones.begin(), desc.bones.end());
        m_fallen.now.assign(start.now.begin(), start.now.end());
        m_fallen.before.assign(start.before.begin(), start.before.end());
        m_fallen.pose = m_fallen.now;
        return std::unique_ptr<ragdoll::Ragdoll>{std::make_unique<FakeRagdoll>(m_fallen)};
    }

private:
    Fallen& m_fallen;
};

// Someone with a character, whose looks hang under it, turned around.
struct Fixture {
    FakeState platform;
    FakeDeviceState device_state;
    FakePhysics3DState physics_state;
    std::vector<Mat4> pose;
    Fallen fallen;
    const core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config,
            std::make_unique<FakeDevice>(device_state)};
    std::unique_ptr<World> world = std::make_unique<World>();
    Physics3D physics;
    Animation animation;
    runtime::Ragdolls ragdolls;
    Entity walker = world->create_entity();
    Entity body = world->create_entity();

    Fixture() {
        REQUIRE(
            physics.initialize(app, std::make_unique<FakePhysics3D>(physics_state)).has_value());
        REQUIRE(animation.initialize(app, std::make_unique<PosedAnimation>(pose)).has_value());
        REQUIRE(ragdolls.initialize(app, animation, physics, std::make_unique<FakeRagdolls>(fallen))
                    .has_value());
        registry().get<Transform>(walker).position = {5.0f, 0.0f, 0.0f};
        registry().emplace<Character3D>(walker);
        registry().get<Transform>(body).rotation =
            core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, core::k_pi);
        REQUIRE(world->set_parent(body, walker).has_value());
        registry().emplace<MeshRenderer>(body, body_model(*app.device(), pose));
        registry().emplace<Animator>(body);
        auto& one = registry().emplace<runtime::Ragdoll>(body);
        one.mass = 80.0f;
        one.bones = {{.joint = "thigh", .to = "shin", .radius = 0.1f},
                     {.joint = "hips", .radius = 0.1f},
                     {.joint = "head", .end = {0.0f, 0.2f, 0.0f}, .radius = 0.1f}};
        physics.attach(world.get());
    }
    ~Fixture() {
        physics.attach(nullptr);
    }
    Registry& registry() {
        return world->registry();
    }
    runtime::Ragdoll& ragdoll() {
        return registry().get<runtime::Ragdoll>(body);
    }
    Vec3 joint(std::size_t index) {
        const Mat4& m = registry().get<Animator>(body).skinning.at(0).at(index);
        return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
    }
    std::size_t characters() const {
        return physics_state.characters.size();
    }
};

TEST_CASE("Ragdolls fall from the pose their clips left, and move the entity along") {
    Fixture f;
    f.physics.step(0.02f);
    f.animation.update(*f.world, 0.1);
    REQUIRE(f.characters() == 1);
    CHECK(f.fallen.alive == 0);

    f.registry().get<Transform>(f.walker).position.x = 5.5f;
    f.ragdoll().limp = true;
    f.ragdoll().push({5.5f, 1.0f, 0.0f}, {0.0f, 0.0f, 30.0f});
    f.animation.update(*f.world, 0.1);
    CHECK(f.fallen.alive == 1);
    CHECK(f.ragdoll().state == runtime::Ragdoll::State::Limp);
    REQUIRE(f.fallen.pushes.size() == 1);
    CHECK(f.ragdoll().pushes.empty());
    // In the world, with where it was an update ago.
    CHECK(f.fallen.now.at(4).columns[3].x == Approx(5.5f));
    CHECK(f.fallen.before.at(4).columns[3].x == Approx(5.0f));
    // The bones it names, sharing its mass by their size.
    REQUIRE(f.fallen.bones.size() == 3);
    CHECK(f.fallen.bones[0].end.y == Approx(0.5f));
    CHECK(f.fallen.bones[2].end.y == Approx(1.8f));
    CHECK(f.fallen.bones[0].mass + f.fallen.bones[1].mass + f.fallen.bones[2].mass ==
          Approx(80.0f));
    CHECK(f.fallen.bones[0].mass > f.fallen.bones[1].mass);
    CHECK((f.fallen.desc.layers & f.fallen.desc.collides_with) == 0);

    // Its character is out of the way, and its bodies step with the physics.
    CHECK_FALSE(f.registry().get<Character3D>(f.walker).enabled);
    f.physics.step(0.02f);
    CHECK(f.characters() == 0);
    CHECK(f.fallen.steps == 1);

    // It lies 3 m farther on, on its back, with its head to +X.
    const Mat4 lies =
        core::translation({8.5f, 0.2f, 0.0f}) *
        core::rotation(core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, core::k_pi / 2)) *
        core::rotation(core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, core::k_pi / 2)) *
        core::translation({0.0f, -1.0f, 0.0f});
    for (std::size_t i = 0; i < f.pose.size(); ++i) {
        f.fallen.pose[i] = lies * f.pose[i];
    }
    f.physics_state.ray_hit =
        physics3d::RayHit{.point = {8.5f, 0.05f, 0.0f}, .normal = {0.0f, 1.0f, 0.0f}};
    f.fallen.resting = true;
    f.physics.update_transforms(0.25f);
    f.animation.update(*f.world, 0.1);
    CHECK(f.fallen.alpha == 0.25f);
    CHECK(f.ragdoll().resting);
    const Vec3 at = f.registry().get<Transform>(f.walker).position;
    CHECK(at.x == Approx(8.5f));
    CHECK(at.y == Approx(0.05f));
    // Over the entity, whose looks are turned around.
    CHECK(f.joint(0).y == Approx(0.15f));
    CHECK(f.joint(4).x == Approx(-0.6f));
    CHECK_FALSE(f.ragdoll().face_up);
    CHECK(f.ragdoll().toward.x == Approx(1.0f));
}

TEST_CASE("Ragdolls are found by rays as their entity while they lie") {
    Fixture f;
    f.ragdoll().limp = true;
    f.animation.update(*f.world, 0.1);
    f.physics_state.ray_hit = physics3d::RayHit{.body = f.fallen.bodies[0], .distance = 1.0f};
    CHECK(f.physics.cast_ray({}, {1.0f, 0.0f, 0.0f}, 5.0f)->entity == f.walker);
    f.ragdoll().limp = false;
    f.animation.update(*f.world, 0.1);
    CHECK(f.physics.cast_ray({}, {1.0f, 0.0f, 0.0f}, 5.0f)->entity == k_no_entity);
}

TEST_CASE("Ragdolls rise from how they lay to their clips again") {
    Fixture f;
    f.ragdoll().limp = true;
    f.ragdoll().rise_seconds = 1.0f;
    f.animation.update(*f.world, 0.1);
    // Head down.
    f.fallen.pose[4] =
        f.fallen.pose[4] * core::rotation(core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.0f));
    f.animation.update(*f.world, 0.1);
    const auto up = [&] {
        return f.registry().get<Animator>(f.body).skinning.at(0).at(4).columns[1].y;
    };
    CHECK(up() == Approx(std::cos(1.0f)));

    f.ragdoll().limp = false;
    f.animation.update(*f.world, 0.1);
    CHECK(f.fallen.alive == 0);
    CHECK(f.ragdoll().state == runtime::Ragdoll::State::Rising);
    CHECK(f.registry().get<Character3D>(f.walker).enabled);
    CHECK(up() == Approx(std::cos(1.0f)));
    f.animation.update(*f.world, 0.5);
    CHECK(up() == Approx(std::cos(0.5f)));
    f.animation.update(*f.world, 0.6);
    CHECK(up() == Approx(1.0f));
    CHECK(f.ragdoll().state == runtime::Ragdoll::State::Posed);
    f.physics.step(0.02f);
    CHECK(f.characters() == 1);
}

TEST_CASE("Ragdolls go with their entity and their world") {
    Fixture f;
    f.ragdoll().limp = true;
    f.animation.update(*f.world, 0.1);
    REQUIRE(f.fallen.alive == 1);
    f.world->destroy_entity(f.body);
    f.animation.update(*f.world, 0.1);
    CHECK(f.fallen.alive == 0);

    Fixture g;
    g.ragdoll().limp = true;
    g.animation.update(*g.world, 0.1);
    REQUIRE(g.fallen.alive == 1);
    g.physics.attach(nullptr);
    g.world.reset();
    World other;
    g.animation.update(other, 0.1);
    CHECK(g.fallen.alive == 0);
}

TEST_CASE("A module without bodies leaves its characters walking") {
    Fixture f;
    f.fallen.bodies.clear();
    f.ragdoll().limp = true;
    f.animation.update(*f.world, 0.1);
    CHECK(f.registry().get<Character3D>(f.walker).enabled);
    CHECK(f.joint(4).y == Approx(1.6f));
}

TEST_CASE("Ragdolls that can't be made leave the pose alone") {
    Fixture f;
    f.fallen.fails = true;
    f.ragdoll().limp = true;
    f.animation.update(*f.world, 0.1);
    CHECK(f.ragdoll().failed);
    CHECK(f.registry().get<Character3D>(f.walker).enabled);
    CHECK(f.joint(4).y == Approx(1.6f));

    Fixture g;
    g.ragdoll().bones[0].to = "tail";
    g.ragdoll().limp = true;
    g.animation.update(*g.world, 0.1);
    CHECK(g.ragdoll().failed);
}

TEST_CASE("Scenes describe ragdolls by their joints") {
    Fixture f;
    const auto loaded = f.app.scenes().parse(R"(
[entities.hero.ragdoll]
mass = 60.0
[entities.hero.ragdoll.bones.hips]
radius = 0.12
[entities.hero.ragdoll.bones.shin]
to = "foot"
radius = 0.06
hinge = [1.0, 0.0, 0.0]
most = 130.0
)");
    REQUIRE(loaded.has_value());
    const auto& one =
        loaded.value()->registry().get<runtime::Ragdoll>(loaded.value()->find("hero"));
    CHECK(one.mass == 60.0f);
    REQUIRE(one.bones.size() == 2);
    const RagdollBone& shin = one.bones[one.bones[0].joint == "shin" ? 0 : 1];
    CHECK(shin.to == "foot");
    CHECK(shin.hinge.has_value());
    CHECK(shin.most == 130.0f);

    for (const char* const wrong :
         {"[entities.a.ragdoll]", "[entities.a.ragdoll]\nmass = 0.0\n[entities.a.ragdoll.bones.b]",
          "[entities.a.ragdoll.bones.b]\nradius = 0.0", "[entities.a.ragdoll.bones.b]\nleast = 5.0",
          "[entities.a.ragdoll.bones.b]\nswing = 200.0",
          "[entities.a.ragdoll.bones.b]\nlong = 1.0"}) {
        CAPTURE(wrong);
        CHECK_FALSE(f.app.scenes().parse(wrong).has_value());
    }
}

} // namespace
