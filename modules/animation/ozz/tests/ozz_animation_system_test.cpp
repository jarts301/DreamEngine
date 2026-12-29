#include "dream/animation/animation.h"
#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_animation_ozz(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::animation;
using doctest::Approx;

namespace {

std::unique_ptr<AnimationSystem> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_animation_ozz(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"ozz"};
    auto created = registry.create<AnimationSystem>(preference, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

// An arm: joint 1 is the root at the origin, and joint 0 its child, 1 above it. Listed child
// first, which the backend must sort out.
constexpr std::array<std::int32_t, 2> k_parents{1, -1};
const std::array<JointTransform, 2> k_rest{
    JointTransform{.translation = {0.0f, 1.0f, 0.0f}},
    JointTransform{},
};

// The root turning a quarter about +Z over a second, from rest.
std::vector<JointTrack> turning_root() {
    std::vector<JointTrack> tracks(2);
    tracks[1].rotations = {
        {0.0f, core::Quat{}},
        {1.0f, core::quat_from_axis_angle({0.0f, 0.0f, 1.0f}, std::numbers::pi_v<float> / 2.0f)},
    };
    return tracks;
}

core::Vec3 position_of(const core::Mat4& matrix) {
    return core::transform_point(matrix, core::Vec3{});
}

struct Arm {
    std::unique_ptr<AnimationSystem> system = make();
    SkeletonHandle skeleton;
    PlayerHandle player;
    ClipHandle turn;
    std::vector<JointTrack> turn_tracks = turning_root();

    Arm() {
        auto made = system->create_skeleton(SkeletonDesc{.parents = k_parents, .rest_pose = k_rest});
        REQUIRE_MESSAGE(made.has_value(), made.error().message);
        skeleton = made.value();
        auto clip = system->create_clip(
            skeleton, ClipDesc{.name = "turn", .duration = 1.0f, .tracks = turn_tracks});
        REQUIRE_MESSAGE(clip.has_value(), clip.error().message);
        turn = clip.value();
        player = system->create_player(skeleton).value();
    }

    // Where the child joint is, posed with these layers.
    core::Vec3 hand(std::span<const Layer> layers) {
        std::array<core::Mat4, 2> model{};
        system->pose(player, layers, model);
        CHECK(position_of(model[1]).x == Approx(0.0f));
        return position_of(model[0]);
    }
};

} // namespace

TEST_CASE("ozz poses a skeleton at rest without layers") {
    Arm arm;
    const core::Vec3 hand = arm.hand({});
    CHECK(hand.x == Approx(0.0f));
    CHECK(hand.y == Approx(1.0f));
}

TEST_CASE("ozz samples a clip between its keys, and keeps rest values it doesn't animate") {
    Arm arm;
    CHECK(arm.system->duration(arm.turn) == Approx(1.0f));

    // A quarter turn about +Z takes the hand from +Y to -X; half of it to between them.
    const std::array end{Layer{.clip = arm.turn, .time = 1.0f}};
    const core::Vec3 turned = arm.hand(end);
    CHECK(turned.x == Approx(-1.0f).epsilon(0.001));
    CHECK(turned.y == Approx(0.0f).epsilon(0.001));

    const std::array middle{Layer{.clip = arm.turn, .time = 0.5f}};
    const core::Vec3 half = arm.hand(middle);
    CHECK(half.x == Approx(-std::sqrt(0.5f)).epsilon(0.001));
    CHECK(half.y == Approx(std::sqrt(0.5f)).epsilon(0.001));
}

TEST_CASE("ozz blends layers by weight") {
    Arm arm;
    // The start and the end of the turn, half each: an eighth of a turn.
    const std::array layers{Layer{.clip = arm.turn, .time = 0.0f, .weight = 1.0f},
                            Layer{.clip = arm.turn, .time = 1.0f, .weight = 1.0f}};
    const core::Vec3 hand = arm.hand(layers);
    CHECK(hand.x == Approx(-std::sqrt(0.5f)).epsilon(0.01));
    CHECK(hand.y == Approx(std::sqrt(0.5f)).epsilon(0.01));

    // Layers that weigh nothing leave the rest pose.
    const std::array none{Layer{.clip = arm.turn, .time = 1.0f, .weight = 0.0f}};
    CHECK(arm.hand(none).y == Approx(1.0f));
}

TEST_CASE("ozz moves only the joints a layer weighs") {
    // The root turning, and the hand moving out to 3 above it, each from a layer of its own.
    Arm arm;
    CHECK(arm.system->supports_joint_weights());
    std::vector<JointTrack> tracks(2);
    tracks[0].translations = {{0.0f, {0.0f, 3.0f, 0.0f}}};
    const ClipHandle reach =
        arm.system
            ->create_clip(arm.skeleton,
                          ClipDesc{.name = "reach", .duration = 1.0f, .tracks = tracks})
            .value();
    const std::array<float, 2> only_hand{1.0f, 0.0f};
    const std::array<float, 2> only_root{0.0f, 1.0f};
    const std::array layers{Layer{.clip = arm.turn, .time = 1.0f, .joints = only_root},
                            Layer{.clip = reach, .time = 0.0f, .joints = only_hand}};
    const core::Vec3 hand = arm.hand(layers);
    CHECK(hand.x == Approx(-3.0f).epsilon(0.001));
    CHECK(std::abs(hand.y) < 0.01f);

    // A joint that no layer weighs stays at rest.
    const std::array root{Layer{.clip = reach, .time = 0.0f, .joints = only_root}};
    CHECK(arm.hand(root).y == Approx(1.0f));
    // And the next pose without weights moves them all.
    const std::array all{Layer{.clip = reach, .time = 0.0f}};
    CHECK(arm.hand(all).y == Approx(3.0f));
}

TEST_CASE("ozz refuses broken skeletons and clips") {
    const std::unique_ptr<AnimationSystem> system = make();
    const std::array<std::int32_t, 2> loop{1, 0};
    CHECK_FALSE(system->create_skeleton(SkeletonDesc{.parents = loop, .rest_pose = k_rest})
                    .has_value());
    const std::array<std::int32_t, 2> outside{5, -1};
    CHECK_FALSE(system->create_skeleton(SkeletonDesc{.parents = outside, .rest_pose = k_rest})
                    .has_value());

    const SkeletonHandle skeleton =
        system->create_skeleton(SkeletonDesc{.parents = k_parents, .rest_pose = k_rest}).value();
    const std::vector<JointTrack> one_track(1);
    CHECK_FALSE(system->create_clip(skeleton, ClipDesc{.name = "short", .duration = 1.0f,
                                                       .tracks = one_track})
                    .has_value());
    std::vector<JointTrack> backwards(2);
    backwards[0].translations = {{0.8f, {}}, {0.2f, {}}};
    CHECK_FALSE(system->create_clip(skeleton, ClipDesc{.name = "backwards", .duration = 1.0f,
                                                       .tracks = backwards})
                    .has_value());
}

TEST_CASE("ozz cooks a clip with fewer keys, poses it as built, and refuses others' clips") {
    Arm arm;
    // The same quarter turn, keyed 30 times a second as exporters bake clips: every key between
    // the first and the last can be left out.
    std::vector<JointTrack> baked(2);
    for (int key = 0; key <= 30; ++key) {
        const float time = static_cast<float>(key) / 30.0f;
        baked[1].rotations.push_back(
            {time, core::quat_from_axis_angle({0.0f, 0.0f, 1.0f},
                                              std::numbers::pi_v<float> / 2.0f * time)});
    }
    const ClipDesc desc{.name = "baked", .duration = 1.0f, .tracks = baked};
    CHECK((arm.system->cooked_format() == "ozz-animation 0.17 archive 1"));
    const auto cooked = arm.system->cook_clip(arm.skeleton, desc, CookOptions{.tolerance = 0.001f});
    REQUIRE_MESSAGE(cooked.has_value(), cooked.error().message);
    const auto every_key = arm.system->cook_clip(arm.skeleton, desc, CookOptions{});
    REQUIRE(every_key.has_value());
    CHECK(cooked.value().size() < every_key.value().size());

    const auto read = arm.system->create_cooked_clip(arm.skeleton, cooked.value());
    REQUIRE_MESSAGE(read.has_value(), read.error().message);
    CHECK(arm.system->duration(read.value()) == Approx(1.0f));
    const std::array middle{Layer{.clip = read.value(), .time = 0.5f}};
    const core::Vec3 half = arm.hand(middle);
    CHECK(half.x == Approx(-std::sqrt(0.5f)).epsilon(0.001));
    CHECK(half.y == Approx(std::sqrt(0.5f)).epsilon(0.001));

    // With every key kept, it poses exactly as the clip built from them.
    const auto exact = arm.system->create_cooked_clip(arm.skeleton, every_key.value());
    const auto built = arm.system->create_clip(arm.skeleton, desc);
    REQUIRE(exact.has_value());
    REQUIRE(built.has_value());
    const std::array exact_layer{Layer{.clip = exact.value(), .time = 0.37f}};
    const std::array built_layer{Layer{.clip = built.value(), .time = 0.37f}};
    const core::Vec3 from_cooked = arm.hand(exact_layer);
    const core::Vec3 from_keys = arm.hand(built_layer);
    CHECK(from_cooked.x == from_keys.x);
    CHECK(from_cooked.y == from_keys.y);

    // Another skeleton, even of as many joints, and damaged bytes, are refused.
    const std::array<JointTransform, 2> longer{
        JointTransform{.translation = {0.0f, 2.0f, 0.0f}},
        JointTransform{},
    };
    const SkeletonHandle other =
        arm.system->create_skeleton(SkeletonDesc{.parents = k_parents, .rest_pose = longer}).value();
    CHECK_FALSE(arm.system->create_cooked_clip(other, cooked.value()).has_value());
    std::vector<std::byte> damaged = cooked.value();
    damaged.resize(damaged.size() / 2);
    CHECK_FALSE(arm.system->create_cooked_clip(arm.skeleton, damaged).has_value());
    CHECK_FALSE(arm.system->create_cooked_clip(arm.skeleton, {}).has_value());
}
