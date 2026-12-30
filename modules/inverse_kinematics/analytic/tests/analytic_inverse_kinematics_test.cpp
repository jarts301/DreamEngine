#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/inverse_kinematics/inverse_kinematics.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void>
register_inverse_kinematics_analytic(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::inverse_kinematics;
using core::Mat4;
using core::Quat;
using core::Vec3;
using doctest::Approx;

std::unique_ptr<InverseKinematics> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_inverse_kinematics_analytic(registry).has_value());
    const std::vector<std::string> preference{"analytic"};
    const core::Config config = core::Config::parse("").value();
    return std::move(registry.create<InverseKinematics>(preference, config).value().instance);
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

// A straight leg that hangs from hips a meter up: thigh, shin and foot, with a toe, and a pocket on
// the thigh. The toe is before the foot in the list, as files may have it.
struct Leg {
    std::array<std::int32_t, 6> parents{-1, 0, 1, 4, 2, 1};
    std::array<Mat4, 6> pose{
        core::translation({0.0f, 1.0f, 0.0f}), core::translation({0.0f, 0.9f, 0.0f}),
        core::translation({0.0f, 0.5f, 0.0f}), core::translation({0.0f, 0.0f, 0.1f}),
        core::translation({0.0f, 0.1f, 0.0f}), core::translation({0.1f, 0.8f, 0.0f})};
    static constexpr Limb limb{1, 2, 4};
};

TEST_CASE("Inverse kinematics brings a foot to where it should be, bending the knee forward") {
    const auto solver = make();
    Leg leg;
    solver->reach(leg.parents, {.limb = Leg::limb, .target = {0.0f, 0.4f, 0.0f}}, leg.pose);
    check_near(at(leg.pose[4]), {0.0f, 0.4f, 0.0f});
    // Bones keep their length, and the hip its place.
    check_near(at(leg.pose[1]), {0.0f, 0.9f, 0.0f});
    CHECK(core::length(at(leg.pose[2]) - at(leg.pose[1])) == Approx(0.4f));
    CHECK(core::length(at(leg.pose[4]) - at(leg.pose[2])) == Approx(0.4f));
    CHECK(at(leg.pose[2]).z > 0.25f);
    // The foot goes along level, as it was posed, with its toe.
    check_near(at(leg.pose[3]), {0.0f, 0.3f, 0.1f});
    // What hangs on the thigh turns with it, and the hips don't move.
    CHECK(core::length(at(leg.pose[5]) - at(leg.pose[1])) == Approx(std::sqrt(0.02f)));
    CHECK(at(leg.pose[5]).z > 0.05f);
    check_near(at(leg.pose[0]), {0.0f, 1.0f, 0.0f});
}

TEST_CASE("Inverse kinematics keeps the way a knee already bends") {
    const auto solver = make();
    Leg leg;
    solver->reach(leg.parents,
                  {.limb = Leg::limb, .target = {0.0f, 0.4f, 0.0f}, .bend = {-1.0f, 0.0f, 0.0f}},
                  leg.pose);
    REQUIRE(at(leg.pose[2]).x < -0.25f);
    solver->reach(leg.parents, {.limb = Leg::limb, .target = {0.0f, 0.3f, 0.1f}}, leg.pose);
    check_near(at(leg.pose[4]), {0.0f, 0.3f, 0.1f});
    CHECK(at(leg.pose[2]).x < -0.25f);
}

TEST_CASE("Inverse kinematics reaches as far as a limb is long, and as much as it is asked to") {
    const auto solver = make();
    Leg away;
    solver->reach(away.parents, {.limb = Leg::limb, .target = {5.0f, 0.9f, 0.0f}}, away.pose);
    CHECK(at(away.pose[4]).x == Approx(0.8f).epsilon(0.01));

    Leg half;
    solver->reach(half.parents,
                  {.limb = Leg::limb,
                   .target = {0.0f, 0.5f, 0.0f},
                   .turn = core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.6f),
                   .weight = 0.5f},
                  half.pose);
    check_near(at(half.pose[4]), {0.0f, 0.3f, 0.0f});
    const Vec3 up = core::transform_direction(half.pose[4], {0.0f, 1.0f, 0.0f});
    CHECK(std::acos(up.y) == Approx(0.3f).epsilon(0.01));

    // Nothing for no weight, nor for joints that aren't there.
    Leg same;
    solver->reach(same.parents, {.limb = Leg::limb, .target = {0.0f, 0.5f, 0.0f}, .weight = 0.0f},
                  same.pose);
    solver->reach(same.parents, {.limb = {1, 2, 9}, .target = {0.0f, 0.5f, 0.0f}}, same.pose);
    check_near(at(same.pose[4]), {0.0f, 0.1f, 0.0f}, 1e-6f);
}

TEST_CASE("Inverse kinematics shares out a turn, and doesn't lean") {
    const auto solver = make();
    // A chest, a neck that takes no part, a head and a hat.
    const std::array<std::int32_t, 4> parents{-1, 0, 1, 2};
    const std::array<Mat4, 4> rest{
        core::translation({0.0f, 1.0f, 0.0f}), core::translation({0.0f, 1.3f, 0.0f}),
        core::translation({0.0f, 1.4f, 0.0f}), core::translation({0.0f, 1.6f, 0.0f})};
    const std::array<AimJoint, 2> joints{{{0, 0.25f}, {2, 0.75f}}};
    const Vec3 to = core::normalized(Vec3{1.0f, -0.6f, 0.4f});

    auto pose = rest;
    solver->aim(parents, {.joints = joints, .to = to}, pose);
    check_near(core::transform_direction(pose[2], {0.0f, 0.0f, 1.0f}), to);
    check_near(core::transform_direction(pose[3], {0.0f, 0.0f, 1.0f}), to);
    // Its ears are level.
    CHECK(core::transform_direction(pose[2], {1.0f, 0.0f, 0.0f}).y == Approx(0.0f).epsilon(1e-3));
    // The chest went a quarter of the way around.
    const Vec3 chest = core::transform_direction(pose[0], {0.0f, 0.0f, 1.0f});
    CHECK(std::atan2(chest.x, chest.z) == Approx(std::atan2(1.0f, 0.4f) * 0.25f).epsilon(0.01));
    CHECK(core::length(at(pose[2]) - at(pose[1])) == Approx(0.1f));

    pose = rest;
    solver->aim(parents, {.joints = joints, .to = to, .weight = 0.0f}, pose);
    check_near(at(pose[3]), {0.0f, 1.6f, 0.0f}, 1e-6f);
    // Straight up has no way round.
    solver->aim(parents, {.joints = joints, .to = {0.0f, 1.0f, 0.0f}}, pose);
    check_near(core::transform_direction(pose[2], {0.0f, 0.0f, 1.0f}), {0.0f, 1.0f, 0.0f});
}

} // namespace
