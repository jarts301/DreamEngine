#include "dream/core/config.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/ragdoll/ragdoll.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace dream::modules {
namespace {

using namespace ragdoll;
using core::Mat4;
using core::Quat;
using core::Vec3;
using physics3d::BodyHandle;
using physics3d::PhysicsWorld;

constexpr float k_to_radians = core::k_pi / 180.0f;
constexpr Vec3 k_up{0.0f, 1.0f, 0.0f};
constexpr Vec3 k_right{1.0f, 0.0f, 0.0f};
// A pose that changes all at once, such as at a cut, doesn't throw a body away.
constexpr float k_fastest = 12.0f;      // Meters each second.
constexpr float k_fastest_turn = 15.0f; // Radians each second.
// It rests once no part has moved faster than this for a while.
constexpr float k_still = 0.12f;
constexpr float k_still_turn = 0.6f;
constexpr float k_still_seconds = 0.4f;

Vec3 position_of(const Mat4& m) {
    return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
}

Vec3 at_most(Vec3 v, float most) {
    const float length = core::length(v);
    return length > most ? v * (most / length) : v;
}

core::Error invalid(const char* message) {
    return core::Error{core::ErrorCode::InvalidArgument, message};
}

// A capsule for each bone, held to the one over it by a joint that bends as far as it does in life.
class JointedRagdoll final : public Ragdoll {
public:
    explicit JointedRagdoll(PhysicsWorld& world) : m_world(world) {}
    ~JointedRagdoll() override {
        // Their joints go with them.
        for (const BodyHandle body : m_bodies) {
            m_world.destroy_body(body);
        }
    }

    JointedRagdoll(const JointedRagdoll&) = delete;
    JointedRagdoll& operator=(const JointedRagdoll&) = delete;

    core::Result<void> build(const RagdollDesc& desc, const Start& start) {
        const std::size_t count = desc.parents.size();
        if (desc.rest.size() != count || start.now.size() != count ||
            (!start.before.empty() && start.before.size() != count)) {
            return invalid("A ragdoll needs each joint at rest and as it falls");
        }
        if (desc.bones.empty()) {
            return invalid("A ragdoll needs bones");
        }
        // The bone of each joint, or -1.
        std::vector<std::int32_t> bone_of(count, -1);
        for (std::size_t i = 0; i < desc.bones.size(); ++i) {
            const Bone& bone = desc.bones[i];
            if (bone.joint < 0 || static_cast<std::size_t>(bone.joint) >= count ||
                bone_of[static_cast<std::size_t>(bone.joint)] >= 0) {
                return invalid("Each of a ragdoll's bones needs a joint of its own");
            }
            if (!(bone.radius > 0.0f) || !(bone.mass > 0.0f)) {
                return invalid("A ragdoll's bones need a radius and a mass over 0");
            }
            if (bone.hinge.has_value() &&
                !(core::length(*bone.hinge) > 0.0f && bone.least <= 0.0f && bone.most >= 0.0f)) {
                return invalid("A bone's hinge needs an axis, and to bend from 0 or less to 0 or "
                               "more degrees");
            }
            bone_of[static_cast<std::size_t>(bone.joint)] = static_cast<std::int32_t>(i);
        }

        for (const Bone& bone : desc.bones) {
            if (auto made = add_body(desc, start, bone); !made.has_value()) {
                return made;
            }
        }
        for (std::size_t i = 0; i < desc.bones.size(); ++i) {
            std::int32_t over = desc.parents[static_cast<std::size_t>(desc.bones[i].joint)];
            for (std::size_t steps = 0;
                 over >= 0 && bone_of[static_cast<std::size_t>(over)] < 0 && steps < count;
                 ++steps) {
                over = desc.parents[static_cast<std::size_t>(over)];
            }
            const std::int32_t held_by = over >= 0 ? bone_of[static_cast<std::size_t>(over)] : -1;
            if (held_by >= 0) {
                if (auto made = add_joint(desc, start, i, static_cast<std::size_t>(held_by));
                    !made.has_value()) {
                    return made;
                }
            }
        }
        order_joints(desc, start, bone_of);
        return {};
    }

    void stepped(float seconds) override {
        float fastest = 0.0f;
        for (std::size_t i = 0; i < m_bodies.size(); ++i) {
            Part& part = m_parts[i];
            part.position_before = part.position;
            part.rotation_before = part.rotation;
            const auto state = m_world.body_state(m_bodies[i]);
            if (!state.has_value()) {
                continue;
            }
            part.position = state->position;
            part.rotation = state->rotation;
            if (state->is_awake) {
                fastest = std::max({fastest, core::length(state->linear_velocity) / k_still,
                                    core::length(state->angular_velocity) / k_still_turn});
            }
        }
        m_still = fastest < 1.0f ? m_still + seconds : 0.0f;
    }

    void pose(float alpha, std::span<Mat4> joints) const override {
        const float t = std::clamp(alpha, 0.0f, 1.0f);
        for (const Follower& follower : m_followers) {
            if (static_cast<std::size_t>(follower.joint) >= joints.size()) {
                continue;
            }
            Mat4& joint = joints[static_cast<std::size_t>(follower.joint)];
            if (follower.part >= 0) {
                const Part& part = m_parts[static_cast<std::size_t>(follower.part)];
                joint = core::translation(core::lerp(part.position_before, part.position, t)) *
                        core::rotation(core::slerp(part.rotation_before, part.rotation, t)) *
                        follower.offset;
            } else {
                joint = joints[static_cast<std::size_t>(follower.parent)] * follower.offset;
            }
        }
    }

    void push(Vec3 point, Vec3 impulse) override {
        const auto nearest = std::ranges::min_element(m_parts, {}, [point](const Part& part) {
            // To the line along its middle.
            const Vec3 half = core::rotate(part.rotation, k_up) * part.half_length;
            const Vec3 from = part.position - half;
            const float squared = core::dot(half, half) * 4.0f;
            const float along =
                squared > 0.0f
                    ? std::clamp(core::dot(point - from, half * 2.0f) / squared, 0.0f, 1.0f)
                    : 0.0f;
            return core::length(point - (from + half * (2.0f * along)));
        });
        if (nearest != m_parts.end()) {
            m_world.add_impulse(m_bodies[static_cast<std::size_t>(nearest - m_parts.begin())],
                                impulse);
            m_still = 0.0f;
        }
    }

    [[nodiscard]] bool resting() const override {
        return m_still >= k_still_seconds;
    }

    [[nodiscard]] std::span<const BodyHandle> bodies() const override {
        return m_bodies;
    }

private:
    struct Part {
        Vec3 position;
        Quat rotation;
        Vec3 position_before;
        Quat rotation_before;
        // Of the line along the middle of its capsule.
        float half_length = 0.0f;
    };
    // A joint that moves with a part, or with the joint over it.
    struct Follower {
        std::int32_t joint = -1;
        std::int32_t part = -1;
        std::int32_t parent = -1;
        Mat4 offset;
    };

    // How a joint is turned now from how it is at rest.
    static Quat turned(const RagdollDesc& desc, const Start& start, std::int32_t joint) {
        const auto index = static_cast<std::size_t>(joint);
        return core::normalized(core::rotation_of(start.now[index]) *
                                core::conjugate(core::rotation_of(desc.rest[index])));
    }

    core::Result<void> add_body(const RagdollDesc& desc, const Start& start, const Bone& bone) {
        const auto index = static_cast<std::size_t>(bone.joint);
        const Mat4& now = start.now[index];
        const std::optional<Mat4> from_rest = core::inverse(desc.rest[index]);
        const std::optional<Mat4> from_now = core::inverse(now);
        if (!from_rest.has_value() || !from_now.has_value()) {
            return invalid("A ragdoll's joints can't have a scale of 0");
        }
        const Vec3 begin = position_of(now);
        const Vec3 end = core::transform_point(now * *from_rest, bone.end);
        const Vec3 along = end - begin;
        // The round ends reach the joint and the end, and don't pass them.
        const float half_length = std::max(core::length(along) * 0.5f - bone.radius, 0.0f);

        physics3d::BodyDesc body;
        if (half_length > 1e-3f) {
            body.shape = physics3d::CapsuleShape{.half_height = half_length, .radius = bone.radius};
        } else {
            body.shape = physics3d::SphereShape{.radius = bone.radius};
        }
        body.position = begin + along * 0.5f;
        body.rotation = core::rotation_between(k_up, along);
        body.mass = bone.mass;
        body.friction = desc.friction;
        body.linear_damping = 0.05f;
        body.angular_damping = 0.4f;
        // Thin parts that fall fast would go through a thin floor.
        body.continuous_collision = true;
        body.layers = desc.layers;
        body.collides_with = desc.collides_with;
        body.user_data = desc.user_data;
        if (!start.before.empty() && start.seconds > 0.0f) {
            const Mat4& before = start.before[index];
            const Vec3 was = core::transform_point(before * *from_now, body.position);
            body.linear_velocity = at_most((body.position - was) / start.seconds, k_fastest);
            Quat turn = core::normalized(core::rotation_of(now) *
                                         core::conjugate(core::rotation_of(before)));
            if (turn.w < 0.0f) {
                turn = Quat{-turn.x, -turn.y, -turn.z, -turn.w};
            }
            const Vec3 axis{turn.x, turn.y, turn.z};
            const float sine = core::length(axis);
            if (sine > 1e-5f) {
                body.angular_velocity =
                    at_most(axis / sine * (2.0f * std::atan2(sine, turn.w) / start.seconds),
                            k_fastest_turn);
            }
        }
        const core::Result<BodyHandle> made = m_world.create_body(body);
        if (!made.has_value()) {
            return made.error();
        }
        m_bodies.push_back(made.value());
        m_parts.push_back(Part{.position = body.position,
                               .rotation = body.rotation,
                               .position_before = body.position,
                               .rotation_before = body.rotation,
                               .half_length = half_length});
        return {};
    }

    core::Result<void> add_joint(const RagdollDesc& desc, const Start& start, std::size_t held,
                                 std::size_t holder) {
        const Bone& bone = desc.bones[held];
        const auto index = static_cast<std::size_t>(bone.joint);
        const Vec3 anchor = position_of(start.now[index]);
        physics3d::JointDesc joint{.body_a = m_bodies[held], .body_b = m_bodies[holder]};
        if (m_world.features().swing_twist) {
            const Vec3 length = bone.end - position_of(desc.rest[index]);
            const Vec3 axis = bone.hinge.value_or(core::length(length) > 1e-4f ? length : k_up);
            // Both frames are the same at rest, and each has turned with its own bone since.
            const Quat frame = core::rotation_between(k_right, axis);
            const float twist = bone.twist * k_to_radians;
            joint.type = physics3d::SwingTwistJoint{
                .anchor = anchor,
                .frame_a = core::normalized(turned(desc, start, bone.joint) * frame),
                .frame_b = core::normalized(turned(desc, start, desc.bones[holder].joint) * frame),
                .swing_radians = bone.hinge.has_value()
                                     ? 0.0f
                                     : std::clamp(bone.swing * k_to_radians, 0.0f, core::k_pi),
                .min_twist_radians = std::max(
                    bone.hinge.has_value() ? bone.least * k_to_radians : -twist, -core::k_pi),
                .max_twist_radians =
                    std::min(bone.hinge.has_value() ? bone.most * k_to_radians : twist, core::k_pi),
                .friction = desc.stiffness * bone.mass,
            };
        } else {
            joint.type = physics3d::PointJoint{anchor};
        }
        const core::Result<physics3d::JointHandle> made = m_world.create_joint(joint);
        if (!made.has_value()) {
            return made.error();
        }
        return {};
    }

    // Each joint with a bone, and each under one, after the joint it hangs from.
    void order_joints(const RagdollDesc& desc, const Start& start,
                      const std::vector<std::int32_t>& bone_of) {
        const std::size_t count = desc.parents.size();
        std::vector<bool> placed(count, false);
        for (bool more = true; more;) {
            more = false;
            for (std::size_t joint = 0; joint < count; ++joint) {
                const std::int32_t parent = desc.parents[joint];
                const std::int32_t part = bone_of[joint];
                if (placed[joint] ||
                    (part < 0 && (parent < 0 || !placed[static_cast<std::size_t>(parent)]))) {
                    continue;
                }
                Follower follower{
                    .joint = static_cast<std::int32_t>(joint), .part = part, .parent = parent};
                if (part >= 0) {
                    const Part& body = m_parts[static_cast<std::size_t>(part)];
                    follower.offset = core::rotation(core::conjugate(body.rotation)) *
                                      core::translation(-body.position) * start.now[joint];
                } else {
                    follower.offset = core::inverse(start.now[static_cast<std::size_t>(parent)])
                                          .value_or(Mat4{}) *
                                      start.now[joint];
                }
                m_followers.push_back(follower);
                placed[joint] = true;
                more = true;
            }
        }
    }

    PhysicsWorld& m_world;
    std::vector<BodyHandle> m_bodies;
    std::vector<Part> m_parts;
    std::vector<Follower> m_followers;
    float m_still = 0.0f;
};

class JointedRagdolls final : public Ragdolls {
public:
    core::Result<std::unique_ptr<Ragdoll>> create(PhysicsWorld& world, const RagdollDesc& desc,
                                                  const Start& start) override {
        auto made = std::make_unique<JointedRagdoll>(world);
        if (auto built = made->build(desc, start); !built.has_value()) {
            return built.error();
        }
        return std::unique_ptr<Ragdoll>{std::move(made)};
    }
};

core::Result<std::unique_ptr<Ragdolls>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Ragdolls>{std::make_unique<JointedRagdolls>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_ragdoll_jointed(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Ragdolls>{.name = "jointed", .create = &create});
}

} // namespace dream::modules
