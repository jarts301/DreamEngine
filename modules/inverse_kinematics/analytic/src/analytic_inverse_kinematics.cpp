#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/inverse_kinematics/inverse_kinematics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>

namespace dream::modules {
namespace {

using namespace inverse_kinematics;
using core::Mat4;
using core::Quat;
using core::Vec3;

using Parents = std::span<const std::int32_t>;
using Pose = std::span<Mat4>;

constexpr float k_tiny = 1e-5f;
// A limb never goes quite straight: a knee that locks jumps as it lets go.
constexpr float k_straightest = 0.999f;

Vec3 position_of(const Mat4& m) {
    return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
}

bool exists(std::int32_t joint, std::size_t count) {
    return joint >= 0 && static_cast<std::size_t>(joint) < count;
}

Vec3 any_across(Vec3 direction) {
    const Vec3 other =
        std::abs(direction.x) < 0.7f ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
    return core::normalized(core::cross(direction, other));
}

// Turns about `center`, then moves by `moved`.
Mat4 turn_about(Vec3 center, Quat turn, Vec3 moved = {}) {
    return core::translation(center + moved) * core::rotation(turn) * core::translation(-center);
}

// The number of the first of `joints` met going up from `joint`, itself included, or -1.
template <std::size_t Count>
int first_above(Parents parents, std::int32_t joint, const std::int32_t (&joints)[Count]) {
    // A loop in a broken skeleton ends here too.
    for (std::size_t steps = 0; exists(joint, parents.size()) && steps < parents.size(); ++steps) {
        for (std::size_t i = 0; i < Count; ++i) {
            if (joints[i] == joint) {
                return static_cast<int>(i);
            }
        }
        joint = parents[static_cast<std::size_t>(joint)];
    }
    return -1;
}

// Works each limb out with the cosine rule, and splits a turn among the joints that aim.
class AnalyticInverseKinematics final : public InverseKinematics {
public:
    void reach(Parents parents, const ReachGoal& goal, Pose pose) const override {
        const std::size_t count = std::min(parents.size(), pose.size());
        const Limb& limb = goal.limb;
        const float weight = std::clamp(goal.weight, 0.0f, 1.0f);
        if (!exists(limb.upper, count) || !exists(limb.middle, count) || !exists(limb.end, count) ||
            !(weight > 0.0f)) {
            return;
        }
        const Vec3 a = position_of(pose[static_cast<std::size_t>(limb.upper)]);
        const Vec3 b = position_of(pose[static_cast<std::size_t>(limb.middle)]);
        const Vec3 c = position_of(pose[static_cast<std::size_t>(limb.end)]);
        const float upper = core::length(b - a);
        const float lower = core::length(c - b);
        const Vec3 target = core::lerp(c, goal.target, weight);
        const Vec3 to_target = target - a;
        const float wanted = core::length(to_target);
        if (upper < k_tiny || lower < k_tiny || wanted < k_tiny) {
            return;
        }
        // A pose that is straighter than that already may stay so.
        const float longest =
            std::max((upper + lower) * k_straightest, std::min(core::length(c - a), upper + lower));
        const float reach = std::clamp(wanted, std::abs(upper - lower) + k_tiny, longest);
        const Vec3 along = to_target / wanted;

        // Which way the middle bends out: as it did, turned with the limb, and the goal's way when
        // it hardly did, changing little by little between them.
        const Quat turned = core::rotation_between(c - a, to_target);
        const Vec3 line = core::length(c - a) > k_tiny ? core::normalized(c - a) : along;
        const Vec3 out = (b - a) - line * core::dot(b - a, line);
        Vec3 bend = core::rotate(turned, out + goal.bend * (0.02f * upper));
        bend = bend - along * core::dot(bend, along);
        bend = core::length(bend) > k_tiny ? core::normalized(bend) : any_across(along);

        const float before = (upper * upper + reach * reach - lower * lower) / (2.0f * reach);
        const float aside = std::sqrt(std::max(upper * upper - before * before, 0.0f));
        const Vec3 new_b = a + along * before + bend * aside;
        const Vec3 new_c = a + along * reach;

        const Quat upper_turn = core::rotation_between(b - a, new_b - a);
        const Quat lower_turn = core::normalized(
            core::rotation_between(core::rotate(upper_turn, c - b), new_c - new_b) * upper_turn);
        const Quat end_turn = core::slerp(Quat{}, goal.turn, weight);
        const Mat4 moves[] = {turn_about(c, end_turn, new_c - c),
                              turn_about(b, lower_turn, new_b - b), turn_about(a, upper_turn)};
        const std::int32_t joints[] = {limb.end, limb.middle, limb.upper};
        for (std::size_t joint = 0; joint < count; ++joint) {
            const int part = first_above(parents, static_cast<std::int32_t>(joint), joints);
            if (part >= 0) {
                pose[joint] = moves[part] * pose[joint];
            }
        }
    }

    void aim(Parents parents, const AimGoal& goal, Pose pose) const override {
        const std::size_t count = std::min(parents.size(), pose.size());
        const float weight = std::clamp(goal.weight, 0.0f, 1.0f);
        if (!(weight > 0.0f) || core::length(goal.from) < k_tiny ||
            core::length(goal.to) < k_tiny || core::length(goal.up) < k_tiny) {
            return;
        }
        // Round and up or down, in angles, of which each joint takes its share from where those
        // under it brought the look.
        const Vec3 up = core::normalized(goal.up);
        const Vec3 from = core::normalized(goal.from);
        const Vec3 to = core::normalized(goal.to);
        const auto level = [up](Vec3 look, Vec3 otherwise) {
            const Vec3 flat = look - up * core::dot(look, up);
            return core::length(flat) > 1e-3f ? core::normalized(flat) : otherwise;
        };
        Vec3 ahead = level(from, level(to, any_across(up)));
        const Vec3 aside = level(to, ahead);
        const float round =
            std::atan2(core::dot(core::cross(ahead, aside), up), core::dot(ahead, aside));
        const auto height = [up](Vec3 look) {
            return std::asin(std::clamp(core::dot(look, up), -1.0f, 1.0f));
        };
        const float rise = height(to) - height(from);
        for (const AimJoint& part : goal.joints) {
            if (!exists(part.joint, count) || !(part.share > 0.0f)) {
                continue;
            }
            const float share = std::clamp(part.share * weight, 0.0f, 1.0f);
            const Quat around = core::quat_from_axis_angle(up, round * share);
            const Quat turn = core::normalized(
                around * core::quat_from_axis_angle(core::cross(ahead, up), rise * share));
            ahead = core::rotate(around, ahead);
            const Mat4 move =
                turn_about(position_of(pose[static_cast<std::size_t>(part.joint)]), turn);
            const std::int32_t joints[] = {part.joint};
            for (std::size_t joint = 0; joint < count; ++joint) {
                if (first_above(parents, static_cast<std::int32_t>(joint), joints) >= 0) {
                    pose[joint] = move * pose[joint];
                }
            }
        }
    }
};

core::Result<std::unique_ptr<InverseKinematics>> create(const core::Config& /*config*/) {
    return std::unique_ptr<InverseKinematics>{std::make_unique<AnalyticInverseKinematics>()};
}

} // namespace

[[nodiscard]] core::Result<void>
register_inverse_kinematics_analytic(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<InverseKinematics>{.name = "analytic", .create = &create});
}

} // namespace dream::modules
