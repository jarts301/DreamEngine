#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/camera_rig/camera_rig.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_camera_rig_third_person(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::camera_rig;
using core::Vec3;
using doctest::Approx;

constexpr float k_frame = 1.0f / 60.0f;

core::Result<core::CreatedModule<CameraRig>> create(const char* settings) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_camera_rig_third_person(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"third_person"};
    return registry.create<CameraRig>(preference, config);
}

std::unique_ptr<CameraRig> make_rig() {
    auto created = create(R"(
[camera_rig.third_person]
radius = 0.2
[camera_rig.third_person.over_shoulder]
height = 1.5
side = 0.5
distance = 2.0
fov = 60.0
[camera_rig.third_person.aim]
height = 1.5
side = 0.5
distance = 1.0
fov = 40.0
[camera_rig.third_person.orbit]
height = 1.5
distance = 4.0
fov = 50.0
)");
    REQUIRE(created.has_value());
    created.value().instance->set_direction(0.0f, 0.0f);
    return std::move(created.value().instance);
}

// A wall across Z, at `z`, that stops what comes to it from either side.
struct Wall final : Obstacles {
    std::optional<float> z;

    float clear_distance(Vec3 from, Vec3 direction, float distance, float radius) const override {
        if (!z.has_value() || direction.z == 0.0f) {
            return distance;
        }
        const float to_wall = (*z - from.z) / direction.z - radius / std::abs(direction.z);
        return to_wall < 0.0f ? distance : std::min(distance, to_wall);
    }
};

CameraPose run(CameraRig& rig, RigInput input, const Obstacles& obstacles, int frames) {
    CameraPose pose;
    input.seconds = k_frame;
    for (int i = 0; i < frames; ++i) {
        pose = rig.update(input, obstacles).value();
    }
    return pose;
}

} // namespace

TEST_CASE("The third-person rig stands behind the character's shoulder and turns") {
    const auto rig = make_rig();
    const Wall open;
    CameraPose pose = run(*rig, {.subject = {1.0f, 0.0f, 2.0f}}, open, 1);
    // Looking along -Z, it is to the right, +X, and behind, +Z.
    CHECK(pose.position.x == Approx(1.5f));
    CHECK(pose.position.y == Approx(1.5f));
    CHECK(pose.position.z == Approx(4.0f));
    CHECK(pose.vertical_fov_degrees == Approx(60.0f));

    // A quarter turn to the right looks along +X.
    pose = run(*rig, {.subject = {1.0f, 0.0f, 2.0f}, .turn = {core::k_pi / 2.0f, 0.0f}}, open, 1);
    const Vec3 forward = core::rotate(pose.rotation, Vec3{0.0f, 0.0f, -1.0f});
    CHECK(forward.x == Approx(1.0f));
    CHECK(pose.position.x == Approx(-1.0f));
    CHECK(pose.position.z == Approx(2.5f));
    const Vec3 ahead = ground_direction(rig->yaw(), 0.0f, 1.0f);
    CHECK(ahead.x == Approx(1.0f));
    CHECK(ground_direction(rig->yaw(), 1.0f, 0.0f).z == Approx(1.0f));

    // It looks up no further than its limit.
    run(*rig, {.turn = {0.0f, 1.0f}}, open, 10);
    CHECK(rig->pitch() == Approx(core::radians(60.0f)));
}

TEST_CASE("The third-person rig comes closer to aim, and back") {
    const auto rig = make_rig();
    const Wall open;
    CHECK(run(*rig, {.aiming = true}, open, 60).position.z == Approx(1.0f));
    CHECK(run(*rig, {.aiming = true}, open, 1).vertical_fov_degrees == Approx(40.0f));
    CHECK(run(*rig, {}, open, 90).position.z == Approx(2.0f).epsilon(0.01));
}

TEST_CASE("The third-person rig changes view over a moment, without a jump") {
    const auto rig = make_rig();
    const Wall open;
    CameraPose last = run(*rig, {}, open, 1);
    rig->set_view(View::Orbit);
    CHECK(rig->view() == View::Orbit);
    float furthest = 0.0f;
    for (int i = 0; i < 60; ++i) {
        const CameraPose pose = run(*rig, {}, open, 1);
        furthest = std::max(furthest, core::length(pose.position - last.position));
        last = pose;
    }
    CHECK(last.position.x == Approx(0.0f));
    CHECK(last.position.z == Approx(4.0f));
    CHECK(last.vertical_fov_degrees == Approx(50.0f));
    CHECK(furthest < 0.2f);

    rig->set_view(View::OverShoulder, true);
    CHECK(run(*rig, {}, open, 1).position.x == Approx(0.5f));
}

TEST_CASE("The third-person rig stays out of walls") {
    const auto rig = make_rig();
    Wall wall;
    run(*rig, {}, wall, 1);
    wall.z = 1.0f;
    // At once, with room for its radius.
    CHECK(run(*rig, {}, wall, 1).position.z == Approx(0.8f));
    // Back again slowly.
    wall.z.reset();
    const float soon = run(*rig, {}, wall, 1).position.z;
    CHECK(soon > 0.8f);
    CHECK(soon < 1.0f);
    CHECK(run(*rig, {}, wall, 120).position.z == Approx(2.0f).epsilon(0.01));
}

TEST_CASE("The third-person rig keeps what it locks on to in view") {
    const auto rig = make_rig();
    const Wall open;
    rig->set_view(View::Orbit, true);
    // Behind it, a little to the left: it turns the short way round.
    const Vec3 enemy{0.5f, 1.0f, 8.0f};
    run(*rig, {.turn = {1.0f, 1.0f}, .lock_on = enemy}, open, 1);
    CHECK(rig->yaw() < 0.0f);
    const CameraPose pose = run(*rig, {.turn = {1.0f, 1.0f}, .lock_on = enemy}, open, 120);
    const Vec3 way = core::normalized(enemy - pose.position);
    CHECK(core::dot(core::rotate(pose.rotation, Vec3{0.0f, 0.0f, -1.0f}), way) > 0.97f);

    // Let go, the player turns it from there.
    const float yaw = rig->yaw();
    run(*rig, {}, open, 1);
    CHECK(rig->yaw() == Approx(yaw));
}

TEST_CASE("The third-person rig smooths steps, and follows a character moved elsewhere") {
    const auto rig = make_rig();
    const Wall open;
    run(*rig, {}, open, 1);
    const float after_step = run(*rig, {.subject = {0.0f, 0.3f, 0.0f}}, open, 1).position.y;
    CHECK(after_step > 1.5f);
    CHECK(after_step < 1.6f);
    CHECK(run(*rig, {.subject = {0.0f, 0.3f, 0.0f}}, open, 90).position.y ==
          Approx(1.8f).epsilon(0.01));
    CHECK(run(*rig, {.subject = {0.0f, 50.0f, 0.0f}}, open, 1).position.y == Approx(51.5f));
    rig->reset();
    CHECK(run(*rig, {.subject = {0.0f, 51.0f, 0.0f}}, open, 1).position.y == Approx(52.5f));
}

TEST_CASE("The third-person rig moves the same at any frame rate") {
    const Wall open;
    const auto slow = make_rig();
    const auto fast = make_rig();
    for (const auto& rig : {slow.get(), fast.get()}) {
        run(*rig, {}, open, 1);
        rig->set_view(View::Orbit);
    }
    const RigInput moved{.subject = {1.0f, 0.2f, 0.0f}};
    CameraPose a;
    CameraPose b;
    for (int i = 0; i < 6; ++i) {
        a = slow->update({.subject = moved.subject, .seconds = 1.0f / 30.0f}, open).value();
    }
    for (int i = 0; i < 24; ++i) {
        b = fast->update({.subject = moved.subject, .seconds = 1.0f / 120.0f}, open).value();
    }
    CHECK(core::length(a.position - b.position) < 0.05f);
}

TEST_CASE("The third-person rig refuses settings that make no sense") {
    CHECK_FALSE(create("[camera_rig.third_person.orbit]\ndistance = -1.0").has_value());
    CHECK_FALSE(create("[camera_rig.third_person]\nradius = \"wide\"").has_value());
    CHECK(create("").has_value());
}
