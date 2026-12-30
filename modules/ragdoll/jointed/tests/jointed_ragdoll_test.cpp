#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/ragdoll/ragdoll.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_ragdoll_jointed(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::ragdoll;
using namespace dream::physics3d;
using core::Mat4;
using core::Quat;
using core::Vec3;
using doctest::Approx;

// Keeps what it is given, and moves nothing: tests do. How joints and falls behave is for the tests
// of the real backends.
class FakeWorld final : public PhysicsWorld {
public:
    struct Body {
        BodyDesc desc;
        BodyState state;
        Vec3 pushed;
    };
    std::map<std::uint32_t, Body> bodies;
    std::vector<JointDesc> joints;
    bool swing_twist = true;
    std::size_t most = 100;

    void set_gravity(Vec3) override {}
    Vec3 gravity() const override {
        return {};
    }
    core::Result<BodyHandle> create_body(const BodyDesc& desc) override {
        if (auto valid = validate(desc); !valid.has_value()) {
            return valid.error();
        }
        if (bodies.size() >= most) {
            return core::Error{core::ErrorCode::OutOfMemory, "full"};
        }
        const BodyHandle handle{.index = m_next++, .generation = 1};
        bodies[handle.index] = {desc, {.position = desc.position, .rotation = desc.rotation}, {}};
        return handle;
    }
    void destroy_body(BodyHandle body) override {
        bodies.erase(body.index);
    }
    std::optional<BodyState> body_state(BodyHandle body) const override {
        const auto found = bodies.find(body.index);
        return found == bodies.end() ? std::nullopt : std::optional(found->second.state);
    }
    void set_transform(BodyHandle, Vec3, Quat) override {}
    void move_kinematic(BodyHandle, Vec3, Quat, float) override {}
    void set_linear_velocity(BodyHandle, Vec3) override {}
    void set_angular_velocity(BodyHandle, Vec3) override {}
    void add_force(BodyHandle, Vec3) override {}
    void add_impulse(BodyHandle body, Vec3 impulse) override {
        bodies.at(body.index).pushed += impulse;
    }
    core::Result<JointHandle> create_joint(const JointDesc& desc) override {
        joints.push_back(desc);
        return JointHandle{.index = 1, .generation = 1};
    }
    void destroy_joint(JointHandle) override {}
    void step(float) override {}
    std::span<const ContactEvent> contact_events() const override {
        return {};
    }
    std::optional<RayHit> cast_ray(Vec3, Vec3, float) const override {
        return std::nullopt;
    }
    void overlap(const Shape&, Vec3, Quat, std::vector<BodyHandle>& found) const override {
        found.clear();
    }
    std::size_t body_count() const override {
        return bodies.size();
    }
    Features features() const override {
        return {.layers = true, .swing_twist = swing_twist};
    }

private:
    std::uint32_t m_next = 1;
};

std::unique_ptr<Ragdolls> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_ragdoll_jointed(registry).has_value());
    const std::vector<std::string> preference{"jointed"};
    const core::Config config = core::Config::parse("").value();
    return std::move(registry.create<Ragdolls>(preference, config).value().instance);
}

Vec3 at(const Mat4& m) {
    return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
}

void check_near(Vec3 a, Vec3 b, float slack = 1e-3f) {
    CAPTURE(a.x);
    CAPTURE(a.y);
    CAPTURE(a.z);
    CHECK(core::length(a - b) < slack);
}

// A root on the floor, hips, a thigh, a joint without a bone, a shin under that, and a toe.
struct Body {
    std::array<std::int32_t, 6> parents{-1, 0, 1, 2, 3, 4};
    std::array<Mat4, 6> rest{
        Mat4{},
        core::translation({0.0f, 1.0f, 0.0f}),
        core::translation({0.0f, 0.9f, 0.0f}),
        core::translation({0.0f, 0.7f, 0.0f}),
        core::translation({0.0f, 0.5f, 0.0f}),
        core::translation({0.0f, 0.0f, 0.1f}),
    };
    std::array<Bone, 3> bones{{
        {.joint = 1, .end = {0.0f, 1.0f, 0.0f}, .radius = 0.15f, .mass = 10.0f},
        {.joint = 2,
         .end = {0.0f, 0.5f, 0.0f},
         .radius = 0.08f,
         .mass = 7.0f,
         .swing = 45.0f,
         .twist = 10.0f},
        {.joint = 4,
         .end = {0.0f, 0.1f, 0.0f},
         .radius = 0.05f,
         .mass = 4.0f,
         .hinge = Vec3{1.0f, 0.0f, 0.0f},
         .most = 130.0f},
    }};
    std::array<Mat4, 6> now = rest;

    [[nodiscard]] RagdollDesc desc() const {
        return {.parents = parents, .rest = rest, .bones = bones, .user_data = 5};
    }
};

TEST_CASE("Ragdoll makes a capsule for each bone, held where it bends") {
    const auto module = make();
    FakeWorld world;
    Body body;
    const auto made = module->create(world, body.desc(), {.now = body.now});
    REQUIRE(made.has_value());
    REQUIRE(made.value()->bodies().size() == 3);

    // One with no length is a ball.
    CHECK(std::holds_alternative<SphereShape>(world.bodies.at(1).desc.shape));
    const BodyDesc& thigh = world.bodies.at(2).desc;
    REQUIRE(std::holds_alternative<CapsuleShape>(thigh.shape));
    // With its round ends, as long as the bone.
    CHECK(std::get<CapsuleShape>(thigh.shape).half_height == Approx(0.12f));
    check_near(thigh.position, {0.0f, 0.7f, 0.0f});
    CHECK(thigh.mass == 7.0f);
    CHECK(thigh.user_data == 5);
    // Its parts don't meet each other.
    CHECK((thigh.layers & thigh.collides_with) == 0);

    REQUIRE(world.joints.size() == 2);
    CHECK(world.joints[0].body_b.index == 1);
    const auto& hip = std::get<SwingTwistJoint>(world.joints[0].type);
    check_near(hip.anchor, {0.0f, 0.9f, 0.0f});
    CHECK(hip.swing_radians == Approx(45.0f * core::k_pi / 180.0f));
    check_near(core::rotate(hip.frame_a, {1.0f, 0.0f, 0.0f}), {0.0f, -1.0f, 0.0f});
    // The shin hangs from the thigh, over the joint without a bone, and only bends back.
    CHECK(world.joints[1].body_b.index == 2);
    const auto& knee = std::get<SwingTwistJoint>(world.joints[1].type);
    CHECK(knee.swing_radians == 0.0f);
    CHECK(knee.min_twist_radians == 0.0f);
    CHECK(knee.max_twist_radians == Approx(130.0f * core::k_pi / 180.0f));
    check_near(core::rotate(knee.frame_a, {1.0f, 0.0f, 0.0f}), {1.0f, 0.0f, 0.0f});
}

TEST_CASE("Ragdoll falls from the pose it is in, as fast as it moved") {
    const auto module = make();
    FakeWorld world;
    Body body;
    // The knee is bent, and the whole of it went 0.1 m along +X in a tenth of a second.
    const Mat4 bend = core::translation({0.0f, 0.5f, 0.0f}) *
                      core::rotation(core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5f)) *
                      core::translation({0.0f, -0.5f, 0.0f});
    body.now[4] = bend * body.now[4];
    body.now[5] = bend * body.now[5];
    std::array<Mat4, 6> before = body.now;
    for (Mat4& joint : before) {
        joint = core::translation({-0.1f, 0.0f, 0.0f}) * joint;
    }
    // The shin also turned.
    before[4] = before[4] * core::rotation(core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.2f));
    const auto made =
        module->create(world, body.desc(), {.now = body.now, .before = before, .seconds = 0.1f});
    REQUIRE(made.has_value());
    check_near(world.bodies.at(1).desc.linear_velocity, {1.0f, 0.0f, 0.0f});
    CHECK(world.bodies.at(3).desc.angular_velocity.x == Approx(2.0f).epsilon(0.01));
    // Its limits are from how it is at rest, and not from how it fell.
    const auto& knee = std::get<SwingTwistJoint>(world.joints[1].type);
    const Quat bent = core::normalized(knee.frame_a * core::conjugate(knee.frame_b));
    CHECK(2.0f * std::acos(bent.w) == Approx(0.5f).epsilon(0.01));

    // The pose it starts with is the one it was in, but for what is over its bones.
    std::array<Mat4, 6> pose{};
    pose[0] = core::translation({3.0f, 0.0f, 0.0f});
    made.value()->pose(1.0f, pose);
    for (std::size_t joint = 1; joint < pose.size(); ++joint) {
        check_near(at(pose[joint]), at(body.now[joint]));
    }
    CHECK(at(pose[0]).x == 3.0f);
}

TEST_CASE("Ragdoll poses joints between two steps of its bodies") {
    const auto module = make();
    FakeWorld world;
    Body body;
    const auto made = module->create(world, body.desc(), {.now = body.now});
    REQUIRE(made.has_value());
    BodyState& shin = world.bodies.at(3).state;
    shin.position += Vec3{0.0f, 0.0f, 1.0f};
    made.value()->stepped(0.02f);
    std::array<Mat4, 6> pose = body.now;
    made.value()->pose(0.5f, pose);
    check_near(at(pose[4]), {0.0f, 0.5f, 0.5f});
    // The toe goes along, and the thigh doesn't.
    check_near(at(pose[5]), {0.0f, 0.0f, 0.6f});
    check_near(at(pose[2]), {0.0f, 0.9f, 0.0f});
    made.value()->pose(1.0f, pose);
    check_near(at(pose[4]), {0.0f, 0.5f, 1.0f});
}

TEST_CASE("Ragdoll takes a push where it lands, and rests once it lies still") {
    const auto module = make();
    FakeWorld world;
    Body body;
    auto made = module->create(world, body.desc(), {.now = body.now});
    REQUIRE(made.has_value());
    Ragdoll& fallen = *made.value();
    fallen.push({0.0f, 0.15f, -0.5f}, {0.0f, 0.0f, 9.0f});
    CHECK(world.bodies.at(3).pushed.z == 9.0f);
    CHECK(world.bodies.at(2).pushed.z == 0.0f);

    world.bodies.at(2).state.linear_velocity = {0.0f, -1.0f, 0.0f};
    for (int i = 0; i < 60; ++i) {
        fallen.stepped(1.0f / 60.0f);
    }
    CHECK_FALSE(fallen.resting());
    world.bodies.at(2).state.linear_velocity = {};
    fallen.stepped(1.0f / 60.0f);
    CHECK_FALSE(fallen.resting());
    for (int i = 0; i < 60; ++i) {
        fallen.stepped(1.0f / 60.0f);
    }
    CHECK(fallen.resting());
    fallen.push({}, {0.0f, 0.0f, 1.0f});
    CHECK_FALSE(fallen.resting());

    made.value().reset();
    CHECK(world.bodies.empty());
}

TEST_CASE(
    "Ragdoll does without limits where the physics has none, and refuses what makes no sense") {
    const auto module = make();
    FakeWorld world;
    world.swing_twist = false;
    Body body;
    CHECK(module->create(world, body.desc(), {.now = body.now}).has_value());
    CHECK(std::holds_alternative<PointJoint>(world.joints.at(0).type));
    CHECK(world.bodies.empty());

    // One that couldn't be finished leaves nothing behind.
    world.most = 2;
    CHECK_FALSE(module->create(world, body.desc(), {.now = body.now}).has_value());
    CHECK(world.bodies.empty());
    world.most = 100;

    RagdollDesc none = body.desc();
    none.bones = {};
    CHECK_FALSE(module->create(world, none, {.now = body.now}).has_value());
    CHECK_FALSE(module->create(world, body.desc(), {}).has_value());
    body.bones[1].joint = 1; // The hips' again.
    CHECK_FALSE(module->create(world, body.desc(), {.now = body.now}).has_value());
    body.bones[1].joint = 2;
    body.bones[2].least = 10.0f;
    CHECK_FALSE(module->create(world, body.desc(), {.now = body.now}).has_value());
}

} // namespace
