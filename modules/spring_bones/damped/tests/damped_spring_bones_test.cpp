#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/module_registry.h"
#include "dream/spring_bones/spring_bones.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_spring_bones_damped(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::spring_bones;
using core::Mat4;
using core::Vec3;
using doctest::Approx;

Vec3 at(const Mat4& m) {
    return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
}

// A head, with three joints of hair that hang 0.1 m each down behind it, a clip on the second, and
// a hand that none of it moves.
struct Hair {
    std::vector<std::int32_t> parents{-1, 0, 1, 2, 2, 0};
    std::vector<Mat4> rest{
        core::translation({0.0f, 1.6f, 0.0f}),  core::translation({0.0f, 1.6f, -0.1f}),
        core::translation({0.0f, 1.5f, -0.1f}), core::translation({0.0f, 1.4f, -0.1f}),
        core::translation({0.1f, 1.5f, -0.1f}), core::translation({0.5f, 1.0f, 0.0f})};
    std::vector<std::int32_t> joints{1, 2, 3};
    Chain chain{.joints = joints, .end = {0.0f, -0.1f, 0.0f}};
    std::vector<Ball> balls;
    std::unique_ptr<SpringBones> module;
    std::unique_ptr<Springs> springs;
    std::vector<Mat4> pose;
    Step step{.seconds = 1.0f / 60.0f};

    Hair() {
        core::ModuleRegistry registry;
        REQUIRE(modules::register_spring_bones_damped(registry).has_value());
        const std::vector<std::string> preference{"damped"};
        const core::Config config = core::Config::parse("").value();
        module = std::move(registry.create<SpringBones>(preference, config).value().instance);
    }
    void make() {
        auto made = module->create(
            {.parents = parents, .rest = rest, .chains = std::span(&chain, 1), .balls = balls});
        REQUIRE(made.has_value());
        springs = std::move(made).value();
    }
    void move(int frames = 1) {
        for (int i = 0; i < frames; ++i) {
            pose = rest;
            springs->move(step, pose);
        }
    }
    // The end of the last bone, in the world.
    [[nodiscard]] Vec3 tip() const {
        return core::transform_point(step.to_world * pose[3], chain.end);
    }
};

} // namespace

TEST_CASE_FIXTURE(Hair, "Hair hangs as it was made while nothing moves") {
    make();
    move(200);
    for (std::size_t joint = 0; joint < pose.size(); ++joint) {
        CHECK(core::length(at(pose[joint]) - at(rest[joint])) < 1e-4f);
    }
    CHECK(core::length(tip() - Vec3{0.0f, 1.3f, -0.1f}) < 1e-4f);
}

TEST_CASE_FIXTURE(Hair, "Hair stays behind what moves, and comes after it") {
    make();
    move();
    step.to_world = core::translation({0.2f, 0.0f, 0.0f});
    move();
    CHECK(tip().x < 0.15f);
    // Its first joint and the rest of the body don't stay behind, and it is as long as ever.
    CHECK(at(pose[1]).x == Approx(0.0f));
    CHECK(at(pose[5]).x == Approx(0.5f));
    CHECK(core::length(at(pose[2]) - at(pose[1])) == Approx(0.1f));
    CHECK(core::length(at(pose[3]) - at(pose[2])) == Approx(0.1f));
    // What hangs from a joint goes along with it.
    CHECK(core::length(at(pose[4]) - at(pose[2])) == Approx(0.1f));
    CHECK(at(pose[4]).y > 1.5f);

    float farthest = 0.0f;
    for (int i = 0; i < 300; ++i) {
        move();
        farthest = std::max(farthest, tip().x);
    }
    CHECK(farthest > 0.2f); // It swings past.
    CHECK(tip().x == Approx(0.2f).epsilon(0.001));
}

TEST_CASE_FIXTURE(Hair, "It looks the same at any frame rate") {
    std::vector<float> ends;
    for (const int rate : {30, 60, 144}) {
        make();
        step.to_world = {};
        step.seconds = 1.0f / static_cast<float>(rate);
        move();
        for (int i = 1; i <= rate / 2; ++i) {
            const float time = static_cast<float>(i) / static_cast<float>(rate);
            step.to_world = core::translation({std::sin(time * 6.0f) * 0.2f, 0.0f, 0.0f});
            move();
        }
        ends.push_back(tip().x);
    }
    CHECK(std::abs(ends[0] - ends[1]) < 0.01f);
    CHECK(std::abs(ends[2] - ends[1]) < 0.01f);
}

TEST_CASE_FIXTURE(Hair, "Gravity pulls it down when its wearer lies down, and wind blows it") {
    chain.swings = 1.0f;
    make();
    SUBCASE("on their back") {
        // The head's back, and its hair, would point along the ground.
        step.to_world =
            core::rotation(core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -core::k_pi * 0.5f));
        move(400);
        const Vec3 root = core::transform_point(step.to_world, at(pose[1]));
        const Vec3 stiff = core::transform_point(step.to_world, Vec3{0.0f, 1.3f, -0.1f});
        CHECK(tip().y < stiff.y - 0.05f);
        CHECK(tip().y < root.y);
    }
    SUBCASE("in the wind") {
        step.wind = {5.0f, 0.0f, 0.0f};
        move(400);
        CHECK(tip().x > 0.03f);
    }
}

TEST_CASE_FIXTURE(Hair, "It stays out of balls, but for where it was made in one") {
    step.wind = {20.0f, 0.0f, 0.0f};
    SUBCASE("beside it") {
        balls.push_back(
            {.joint = 0, .from = {0.2f, 0.2f, -0.1f}, .to = {0.2f, -0.6f, -0.1f}, .radius = 0.15f});
        chain.radius = 0.01f;
        make();
        move(400);
        CHECK(tip().x < 0.045f);
        CHECK(tip().x > 0.03f);
    }
    SUBCASE("around it") {
        step.wind = {};
        balls.push_back({.joint = 0, .radius = 0.5f});
        make();
        move(100);
        CHECK(core::length(tip() - Vec3{0.0f, 1.3f, -0.1f}) < 1e-3f);
    }
}

TEST_CASE_FIXTURE(Hair, "It hangs still after a jump, a long frame or when it settles") {
    make();
    move();
    step.to_world = core::translation({50.0f, 0.0f, 0.0f});
    move();
    CHECK(tip().x == Approx(50.0f));
    step.to_world = core::translation({50.3f, 0.0f, 0.0f});
    SUBCASE("settled") {
        springs->settle();
        move();
        CHECK(tip().x == Approx(50.3f));
    }
    SUBCASE("and stays whole") {
        step.seconds = 5.0f;
        move();
        CHECK(std::abs(tip().x - 50.3f) < 0.31f);
        step.seconds = 0.0f;
        const float before = tip().x;
        move();
        CHECK(tip().x == Approx(before));
    }
}

TEST_CASE_FIXTURE(Hair, "Joints that aren't there make no springs") {
    joints = {1, 9};
    chain.joints = joints;
    CHECK_FALSE(module->create({.parents = parents, .rest = rest, .chains = std::span(&chain, 1)})
                    .has_value());
    joints = {1, 2};
    balls.push_back({.joint = -1});
    CHECK_FALSE(
        module
            ->create(
                {.parents = parents, .rest = rest, .chains = std::span(&chain, 1), .balls = balls})
            .has_value());
}
