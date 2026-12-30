#include "dream/runtime/inverse_kinematics.h"

#include "dream/core/log.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/profile.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "pose_tools.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Quat;
using core::Vec3;

constexpr float k_to_radians = core::k_pi / 180.0f;
// A foot this far over the height it stands at is on its way to its next step, and no longer lies
// on the ground.
constexpr float k_lifted = 0.15f;

core::Result<void> read_legs(ComponentContext& context) {
    if (auto known = context.data.check_keys(
            {"joints", "hips", "knees", "up", "down", "tilt", "speed", "enabled"});
        !known.has_value()) {
        return known;
    }
    Legs legs;
    SettingReader read(context.data);
    read.take([&] { return read.data().strings("joints"); }, legs.joints);
    if (context.data.has("hips")) {
        read.text("hips", legs.hips);
    }
    read.vec3("knees", legs.knees);
    read.number("up", legs.up);
    read.number("down", legs.down);
    read.number("tilt", legs.tilt);
    read.number("speed", legs.speed);
    read.flag("enabled", legs.enabled);
    if (legs.joints.empty() || legs.joints.size() % 3 != 0) {
        read.fail("'joints' must have three names for each leg: its two bones and its foot");
    }
    if (!(legs.up >= 0.0f) || !(legs.down >= 0.0f) || !(legs.tilt >= 0.0f) ||
        !(legs.speed > 0.0f)) {
        read.fail("'up', 'down' and 'tilt' can't be negative, and 'speed' must be over 0");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Legs>(context.entity, std::move(legs));
    return {};
}

core::Result<void> read_look_at(ComponentContext& context) {
    if (auto known = context.data.check_keys({"joints", "shares", "target", "point", "eyes",
                                              "facing", "most", "gives_up", "speed", "enabled"});
        !known.has_value()) {
        return known;
    }
    LookAt look;
    SettingReader read(context.data);
    read.take([&] { return read.data().strings("joints"); }, look.joints);
    if (context.data.has("shares")) {
        read.take([&] { return read.data().numbers("shares"); }, look.shares);
        if (look.shares.size() != look.joints.size()) {
            read.fail("'shares' must have a number for each of 'joints'");
        }
    }
    if (context.data.has("target")) {
        std::string name;
        read.text("target", name);
        look.target = context.find(name);
        if (look.target == k_no_entity) {
            read.fail("no entity named '" + name + "' to look at");
        }
    }
    read.vec3("point", look.point);
    read.vec3("eyes", look.eyes);
    read.vec3("facing", look.facing);
    read.number("most", look.most);
    read.number("gives_up", look.gives_up);
    read.number("speed", look.speed);
    read.flag("enabled", look.enabled);
    if (look.joints.empty()) {
        read.fail("'joints' must name what turns, from the lowest up");
    }
    if (!(look.most >= 0.0f && look.gives_up >= look.most && look.gives_up <= 180.0f)) {
        read.fail("'most' and 'gives_up' must be from 0 to 180, in that order");
    }
    if (!(look.speed > 0.0f) || !(core::length(look.facing) > 0.0f)) {
        read.fail("'speed' must be over 0, and 'facing' a direction");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<LookAt>(context.entity, std::move(look));
    return {};
}

// How much of the way to go this frame.
float part_of(float speed, float seconds) {
    return 1.0f - std::exp(-speed * std::max(seconds, 0.0f));
}

// Whether its feet belong on the ground. A character on stairs leaves it for a moment at each step,
// which isn't a jump.
bool stands(const Registry& registry, Entity character, Legs& legs, float seconds) {
    constexpr float k_moment = 0.2f;
    constexpr float k_jumps = 2.5f; // Meters each second.
    const auto* const walks =
        character == k_no_entity ? nullptr : &registry.get<Character3D>(character);
    if (walks != nullptr ? walks->stands() : legs.stands) {
        legs.in_air = 0.0f;
        return true;
    }
    legs.in_air += seconds;
    return walks != nullptr && legs.in_air < k_moment && walks->velocity.y < k_jumps;
}

// The joints by name, or an empty list after logging the first that isn't there.
std::vector<std::int32_t> joints_named(const Pose& pose, const std::vector<std::string>& names,
                                       const char* component) {
    std::vector<std::int32_t> joints;
    for (const std::string& name : names) {
        joints.push_back(joint_named(pose.skeleton, name));
        if (joints.back() < 0) {
            DREAM_LOG_ERROR("Entity {}'s {} name the joint '{}', which its model doesn't have",
                            entt::to_integral(pose.entity), component, name);
            return {};
        }
    }
    return joints;
}

} // namespace

class InverseKinematics::Adjuster final : public PoseAdjuster {
public:
    explicit Adjuster(InverseKinematics& owner) : m_owner(owner) {}
    void adjust(Pose& pose) override {
        m_owner.adjust(pose);
    }

private:
    InverseKinematics& m_owner;
};

InverseKinematics::InverseKinematics() = default;
InverseKinematics::~InverseKinematics() = default;

core::Result<void> InverseKinematics::initialize(App& app, Animation& animation) {
    auto module = app.create_module<inverse_kinematics::InverseKinematics>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, animation, std::move(module).value());
}

core::Result<void>
InverseKinematics::initialize(App& app, Animation& animation,
                              std::unique_ptr<inverse_kinematics::InverseKinematics> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "InverseKinematics needs an inverse_kinematics module"};
    }
    m_module = std::move(module);
    m_adjuster = std::make_shared<Adjuster>(*this);
    animation.add_adjuster(m_adjuster);

    using core::FieldInfo;
    using core::FieldKind;
    const auto number = [](const char* name, double fallback, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = core::ConfigValue{fallback},
                         .help = help};
    };
    const auto direction = [](const char* name, std::vector<double> fallback, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Vec3,
                         .fallback = core::ConfigValue{std::move(fallback)},
                         .help = help};
    };
    const FieldInfo enabled{
        .name = "enabled", .kind = FieldKind::Flag, .fallback = core::ConfigValue{true}};
    app.scenes().register_component(
        "legs", &read_legs,
        {direction("knees", {0.0, 0.0, 1.0}, "Which way they bend, in the model's space"),
         number("up", 0.4, "How far over itself a foot finds ground, in meters"),
         number("down", 0.4, "How far under itself a foot finds ground, in meters"),
         number("tilt", 35.0, "The most that a foot turns to lie on a slope, in degrees"),
         number("speed", 14.0, "How quickly feet follow the ground"), enabled});
    app.scenes().register_component(
        "look_at", &read_look_at,
        {direction("point", {0.0, 0.0, 0.0}, "From the target, or in the world without one"),
         direction("eyes", {0.0, 0.1, 0.1}, "Where they are from the last joint, in its space"),
         direction("facing", {0.0, 0.0, 1.0}, "Which way the model looks at rest"),
         number("most", 70.0, "How far it turns, in degrees"),
         number("gives_up", 110.0, "Farther around than this, it doesn't try, in degrees"),
         number("speed", 6.0, "How quickly it turns"), enabled});
    return {};
}

void InverseKinematics::set_physics(const Physics3D* physics, std::uint32_t ground) {
    m_physics = physics;
    m_ground = ground;
}

void InverseKinematics::adjust(Pose& pose) {
    Registry& registry = pose.world.registry();
    if (Legs* const legs = registry.try_get<Legs>(pose.entity); legs != nullptr && !legs->failed) {
        place(pose, *legs);
    }
    // After the legs, which move the head along with the hips.
    if (LookAt* const look = registry.try_get<LookAt>(pose.entity);
        look != nullptr && !look->failed) {
        turn(pose, *look);
    }
}

void InverseKinematics::place(Pose& pose, Legs& legs) {
    if (m_physics == nullptr || legs.joints.size() < 3) {
        return;
    }
    DREAM_PROFILE_ZONE("Legs");
    const std::vector<std::int32_t> joints = joints_named(pose, legs.joints, "legs");
    const std::int32_t hips = legs.hips.empty() && !joints.empty()
                                  ? pose.skeleton.parents[static_cast<std::size_t>(joints[0])]
                                  : joint_named(pose.skeleton, legs.hips);
    if (joints.empty() || (!legs.hips.empty() && hips < 0)) {
        if (!joints.empty()) {
            DREAM_LOG_ERROR("Entity {}'s legs hang from '{}', which its model doesn't have",
                            entt::to_integral(pose.entity), legs.hips);
        }
        legs.failed = true;
        return;
    }

    const Registry& registry = pose.world.registry();
    const Mat4 matrix = matrix_now(registry, pose.entity);
    const std::optional<Mat4> inverse = core::inverse(matrix);
    if (!inverse.has_value()) {
        return;
    }
    const Entity character = character_of(registry, pose.entity);
    const float part = legs.started ? part_of(legs.speed, pose.seconds) : 1.0f;
    const bool places = legs.enabled && stands(registry, character, legs, pose.seconds);
    legs.weight += ((places ? 1.0f : 0.0f) - legs.weight) * part;
    legs.started = true;

    // Up in the world and a meter of it, in the model's space.
    const Vec3 risen = core::transform_direction(*inverse, Vec3{0.0f, 1.0f, 0.0f});
    const float meter = core::length(risen);
    const Vec3 up = risen / meter;

    legs.feet.resize(joints.size() / 3);
    float lowest = legs.up * meter;
    for (std::size_t i = 0; i < legs.feet.size(); ++i) {
        Legs::Foot& foot = legs.feet[i];
        const Vec3 at = position_of(pose.joints[static_cast<std::size_t>(joints[i * 3 + 2])]);
        const float height = core::dot(at, up);
        const Vec3 from = core::transform_point(matrix, at + up * (legs.up * meter - height));
        const auto hit =
            m_physics->cast_ray(from, Vec3{0.0f, -1.0f, 0.0f}, legs.up + legs.down,
                                QueryFilter3D{.layers = m_ground, .ignore = character});
        // One that starts inside of something, such as a wall, says nothing about the ground.
        foot.found = hit.has_value() && hit->distance > 1e-3f;
        float rise = 0.0f;
        Vec3 normal = up;
        if (foot.found) {
            rise = core::dot(core::transform_point(*inverse, hit->point), up);
            normal = core::normalized(core::transform_direction(*inverse, hit->normal));
            const Quat tilt = core::rotation_between(up, normal);
            const float angle = 2.0f * std::acos(std::clamp(tilt.w, -1.0f, 1.0f));
            const float most = legs.tilt * k_to_radians;
            if (angle > most) {
                normal = core::rotate(core::slerp(Quat{}, tilt, most / angle), up);
            }
        }
        foot.rise += (rise - foot.rise) * part;
        foot.normal = core::normalized(core::lerp(foot.normal, normal, part));
        lowest = std::min(lowest, foot.rise);
    }
    legs.hips_moved = lowest * legs.weight;
    if (legs.weight < 1e-3f) {
        return;
    }

    // Where each foot goes is from the pose of its clips, before the hips move.
    std::vector<inverse_kinematics::ReachGoal> goals;
    for (std::size_t i = 0; i < legs.feet.size(); ++i) {
        const Legs::Foot& foot = legs.feet[i];
        const auto end = static_cast<std::size_t>(joints[i * 3 + 2]);
        const Vec3 at = position_of(pose.joints[end]);
        const float sole = std::max(position_of(pose.rest[end]).y, 0.0f);
        const float lifted = (core::dot(at, up) - sole) / (k_lifted * meter);
        const float lies = std::clamp(1.0f - lifted, 0.0f, 1.0f) * legs.weight;
        goals.push_back({
            .limb = {joints[i * 3], joints[i * 3 + 1], joints[i * 3 + 2]},
            // The ankle stands over the slope along it, and not straight up.
            .target = at + up * (foot.rise * legs.weight) + (foot.normal - up) * (sole * lies),
            .turn = core::slerp(Quat{}, core::rotation_between(up, foot.normal), lies),
            .bend = legs.knees,
        });
    }
    const Mat4 move = core::translation(up * legs.hips_moved);
    if (hips >= 0) {
        for (std::size_t joint = 0; joint < pose.joints.size(); ++joint) {
            auto over = static_cast<std::int32_t>(joint);
            for (std::size_t steps = 0; over >= 0 && over != hips && steps < pose.joints.size();
                 ++steps) {
                over = pose.skeleton.parents[static_cast<std::size_t>(over)];
            }
            if (over == hips) {
                pose.joints[joint] = move * pose.joints[joint];
            }
        }
    }
    for (const inverse_kinematics::ReachGoal& goal : goals) {
        m_module->reach(pose.skeleton.parents, goal, pose.joints);
    }
}

void InverseKinematics::turn(Pose& pose, LookAt& look) {
    if (look.joints.empty()) {
        return;
    }
    DREAM_PROFILE_ZONE("Look at");
    const std::vector<std::int32_t> joints = joints_named(pose, look.joints, "look_at");
    if (joints.empty()) {
        look.failed = true;
        return;
    }
    const Registry& registry = pose.world.registry();
    const std::optional<Mat4> inverse = core::inverse(matrix_now(registry, pose.entity));
    if (!inverse.has_value()) {
        return;
    }
    const auto last = static_cast<std::size_t>(joints.back());
    const Vec3 facing = core::normalized(look.facing);
    const Vec3 target = look.target != k_no_entity && registry.valid(look.target)
                            ? core::transform_point(matrix_now(registry, look.target), look.point)
                            : look.point;
    const Vec3 way = core::transform_point(*inverse, target) -
                     core::transform_point(pose.joints[last], look.eyes);

    bool tries = look.enabled && core::length(way) > 1e-3f &&
                 (look.target == k_no_entity || registry.valid(look.target));
    Vec3 wanted = facing;
    if (tries) {
        const Quat turn = core::rotation_between(facing, way);
        const float angle = 2.0f * std::acos(std::clamp(turn.w, -1.0f, 1.0f)) / k_to_radians;
        tries = angle <= look.gives_up;
        wanted = core::rotate(
            angle > look.most ? core::slerp(Quat{}, turn, look.most / angle) : turn, facing);
    }
    const float part = look.started ? part_of(look.speed, pose.seconds) : 1.0f;
    look.weight += ((tries ? 1.0f : 0.0f) - look.weight) * part;
    if (!look.started) {
        look.looking = wanted;
        look.started = true;
    } else if (tries) {
        look.looking = core::normalized(core::rotate(
            core::slerp(Quat{}, core::rotation_between(look.looking, wanted), part), look.looking));
    }
    if (look.weight < 1e-3f) {
        return;
    }

    std::vector<inverse_kinematics::AimJoint> parts;
    for (std::size_t i = 0; i < joints.size(); ++i) {
        parts.push_back({joints[i], i < look.shares.size()
                                        ? look.shares[i]
                                        : 1.0f / static_cast<float>(joints.size())});
    }
    // From where the clips have the head look, so that all of the way there is left to turn.
    const Quat posed =
        core::rotation_of(pose.joints[last]) * core::conjugate(core::rotation_of(pose.rest[last]));
    m_module->aim(
        pose.skeleton.parents,
        {.joints = parts,
         .from = core::rotate(posed, facing),
         .to = look.looking,
         .up = core::normalized(core::transform_direction(*inverse, Vec3{0.0f, 1.0f, 0.0f})),
         .weight = look.weight},
        pose.joints);
}

} // namespace dream::runtime
