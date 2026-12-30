#include "dream/runtime/ragdolls.h"

#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/profile.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/scene_loader.h"
#include "pose_tools.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Quat;
using core::Vec3;

// How far under a limp body its entity looks for the ground.
constexpr float k_ground_reach = 1.0f;

core::Result<void> read_bone(const ComponentData& data, RagdollBone& bone) {
    if (auto known =
            data.check_keys({"to", "end", "radius", "hinge", "least", "most", "swing", "twist"});
        !known.has_value()) {
        return known;
    }
    SettingReader read(data);
    if (data.has("to")) {
        read.text("to", bone.to);
    }
    read.vec3("end", bone.end);
    read.number("radius", bone.radius);
    if (data.has("hinge")) {
        Vec3 axis;
        read.vec3("hinge", axis);
        bone.hinge = axis;
    }
    read.number("least", bone.least);
    read.number("most", bone.most);
    read.number("swing", bone.swing);
    read.number("twist", bone.twist);
    if (!(bone.radius > 0.0f)) {
        read.fail("'radius' must be over 0");
    }
    if (bone.hinge.has_value() && !(core::length(*bone.hinge) > 0.0f)) {
        read.fail("'hinge' must be a direction");
    }
    if (!(bone.least >= -180.0f && bone.least <= 0.0f && bone.most >= 0.0f &&
          bone.most <= 180.0f)) {
        read.fail("'least' must be from -180 to 0, and 'most' from 0 to 180");
    }
    if (!(bone.swing >= 0.0f && bone.swing <= 180.0f && bone.twist >= 0.0f &&
          bone.twist <= 180.0f)) {
        read.fail("'swing' and 'twist' must be from 0 to 180");
    }
    return read.result();
}

core::Result<void> read_ragdoll(ComponentContext& context) {
    if (auto known = context.data.check_keys(
            {"mass", "friction", "stiffness", "rise_seconds", "limp", "bones"});
        !known.has_value()) {
        return known;
    }
    Ragdoll one;
    SettingReader read(context.data);
    read.number("mass", one.mass);
    read.number("friction", one.friction);
    read.number("stiffness", one.stiffness);
    read.number("rise_seconds", one.rise_seconds);
    read.flag("limp", one.limp);
    if (!(one.mass > 0.0f) || !(one.friction >= 0.0f) || !(one.stiffness >= 0.0f) ||
        !(one.rise_seconds >= 0.0f)) {
        read.fail("'mass' must be over 0, and the rest can't be negative");
    }
    const ComponentData bones = context.data.child("bones");
    for (const std::string& joint : bones.tables()) {
        RagdollBone bone{.joint = joint};
        if (auto done = read_bone(bones.child(joint), bone); !done.has_value()) {
            return done;
        }
        one.bones.push_back(std::move(bone));
    }
    if (one.bones.empty()) {
        read.fail("a ragdoll needs 'bones', each a table named after its joint");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Ragdoll>(context.entity, std::move(one));
    return {};
}

float volume(float length, float radius) {
    const float straight = std::max(length - 2.0f * radius, 0.0f);
    return core::k_pi * radius * radius * (straight + radius * 4.0f / 3.0f);
}

// A joint's place, turn and scale over its parent.
struct Local {
    Vec3 position;
    Quat rotation;
    Vec3 scale;
};

Local local_of(const Mat4& m) {
    const auto length = [&m](std::size_t column) {
        const core::Vec4& c = m.columns[column];
        return core::length(Vec3{c.x, c.y, c.z});
    };
    return {position_of(m), core::rotation_of(m), {length(0), length(1), length(2)}};
}

} // namespace

class Ragdolls::Adjuster final : public PoseAdjuster {
public:
    explicit Adjuster(Ragdolls& owner) : m_owner(owner) {}
    void adjust(Pose& pose) override {
        m_owner.adjust(pose);
    }
    void done(World& world) override {
        m_owner.done(world);
    }

private:
    Ragdolls& m_owner;
};

Ragdolls::Ragdolls() = default;

Ragdolls::~Ragdolls() {
    for (auto& [key, live] : m_live) {
        let_go(live);
    }
}

core::Result<void> Ragdolls::initialize(App& app, Animation& animation, Physics3D& physics) {
    auto module = app.create_module<ragdoll::Ragdolls>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, animation, physics, std::move(module).value());
}

core::Result<void> Ragdolls::initialize(App& app, Animation& animation, Physics3D& physics,
                                        std::unique_ptr<ragdoll::Ragdolls> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Ragdolls needs a ragdoll module"};
    }
    m_module = std::move(module);
    m_physics = &physics;
    m_adjuster = std::make_shared<Adjuster>(*this);
    animation.add_adjuster(m_adjuster);
    m_stepped = app.events().subscribe<PhysicsStepped3D>([this](const PhysicsStepped3D& step) {
        if (step.physics == m_physics) {
            for (auto& [key, live] : m_live) {
                if (live.body != nullptr) {
                    live.body->stepped(step.seconds);
                }
            }
        }
    });

    using core::FieldInfo;
    using core::FieldKind;
    const auto number = [](const char* name, double fallback, const char* help) {
        return FieldInfo{.name = name,
                         .kind = FieldKind::Number,
                         .fallback = core::ConfigValue{fallback},
                         .help = help};
    };
    app.scenes().register_component(
        "ragdoll", &read_ragdoll,
        {number("mass", 75.0, "In kilograms, shared among the bones by their size"),
         number("friction", 0.7, "How hard it slides"),
         number("stiffness", 0.05, "How hard its joints are to move"),
         number("rise_seconds", 0.5, "How long it takes from how it lay to its clips again"),
         FieldInfo{.name = "limp",
                   .kind = FieldKind::Flag,
                   .fallback = core::ConfigValue{false},
                   .help = "Whether it falls at once"}});
    return {};
}

void Ragdolls::set_layers(std::uint32_t layers, std::uint32_t collides_with) {
    m_layers = layers;
    m_collides_with = collides_with & ~layers;
}

void Ragdolls::let_go(Live& live) {
    if (live.body != nullptr) {
        for (const physics3d::BodyHandle body : live.body->bodies()) {
            m_physics->disclaim(body);
        }
        live.body.reset();
    }
}

void Ragdolls::adjust(Pose& pose) {
    Registry& registry = pose.world.registry();
    Ragdoll* const one = registry.try_get<Ragdoll>(pose.entity);
    if (one == nullptr || one->failed) {
        return;
    }
    DREAM_PROFILE_ZONE("Ragdoll");
    Live& live =
        m_live[{pose.world.id(), static_cast<std::uint32_t>(entt::to_integral(pose.entity))}];
    live.seen = m_update;
    const Mat4 matrix = matrix_now(registry, pose.entity);
    if (one->limp && live.body == nullptr) {
        fall(pose, *one, live, matrix);
    }
    if (one->limp && live.body != nullptr) {
        lie(pose, *one, live, matrix);
    } else {
        rise(pose, *one, live);
    }
    one->pushes.clear();

    const Mat4 now = matrix_now(registry, pose.entity);
    live.before.resize(pose.joints.size());
    for (std::size_t joint = 0; joint < pose.joints.size(); ++joint) {
        live.before[joint] = now * pose.joints[joint];
    }
}

void Ragdolls::fall(Pose& pose, Ragdoll& one, Live& live, const Mat4& matrix) {
    Registry& registry = pose.world.registry();
    const auto fails = [&](const std::string& why) {
        DREAM_LOG_ERROR("Entity {}'s ragdoll: {}", entt::to_integral(pose.entity), why);
        one.failed = true;
    };
    physics3d::PhysicsWorld* const physics = m_physics->backend();
    if (physics == nullptr) {
        fails("the physics isn't initialized");
        return;
    }

    // The bones from the scene's names, in the skeleton's measures, and their shares of the mass.
    const float scale = core::length(core::transform_direction(matrix, Vec3{0.0f, 1.0f, 0.0f}));
    std::vector<ragdoll::Bone> bones;
    float whole = 0.0f;
    for (const RagdollBone& named : one.bones) {
        const std::int32_t joint = joint_named(pose.skeleton, named.joint);
        const std::int32_t to = named.to.empty() ? joint : joint_named(pose.skeleton, named.to);
        if (joint < 0 || to < 0) {
            fails(std::format("the model has no joint '{}'", joint < 0 ? named.joint : named.to));
            return;
        }
        const Vec3 end =
            named.to.empty()
                ? core::transform_point(pose.rest[static_cast<std::size_t>(joint)], named.end)
                : position_of(pose.rest[static_cast<std::size_t>(to)]);
        const float length =
            core::length(end - position_of(pose.rest[static_cast<std::size_t>(joint)])) * scale;
        bones.push_back({.joint = joint,
                         .end = end,
                         .radius = named.radius,
                         .mass = volume(length, named.radius),
                         .hinge = named.hinge,
                         .least = named.least,
                         .most = named.most,
                         .swing = named.swing,
                         .twist = named.twist});
        whole += bones.back().mass;
    }
    for (ragdoll::Bone& bone : bones) {
        bone.mass *= one.mass / whole;
    }

    const Entity character = character_of(registry, pose.entity);
    const Entity owner = character != k_no_entity ? character : pose.entity;
    m_joints.resize(pose.joints.size());
    for (std::size_t joint = 0; joint < pose.joints.size(); ++joint) {
        m_joints[joint] = matrix * pose.joints[joint];
    }
    // Not from an update before a change of model.
    const bool moved = live.before.size() == m_joints.size() && pose.seconds > 0.0f;
    auto made = m_module->create(
        *physics,
        {.parents = pose.skeleton.parents,
         .rest = pose.rest,
         .bones = bones,
         .friction = one.friction,
         .stiffness = one.stiffness,
         .layers = m_layers,
         .collides_with = m_collides_with,
         .user_data = static_cast<std::uint64_t>(entt::to_integral(owner))},
        {.now = m_joints,
         .before = moved ? std::span<const Mat4>(live.before) : std::span<const Mat4>{},
         .seconds = pose.seconds});
    if (!made.has_value()) {
        fails(made.error().message);
        return;
    }
    live.body = std::move(made).value();
    for (const physics3d::BodyHandle body : live.body->bodies()) {
        m_physics->claim(body, owner);
    }
    live.owner = owner;
    live.walked = character != k_no_entity && registry.get<Character3D>(character).enabled &&
                  !live.body->bodies().empty();
    if (live.walked) {
        registry.get<Character3D>(character).enabled = false;
    }
    live.rising = 0.0f;

    // The first bone is the one with no other over it.
    live.first = bones.front().joint;
    live.first_radius = bones.front().radius;
    for (std::int32_t joint = live.first; joint >= 0;
         joint = pose.skeleton.parents[static_cast<std::size_t>(joint)]) {
        for (const ragdoll::Bone& bone : bones) {
            if (bone.joint == joint) {
                live.first = joint;
                live.first_radius = bone.radius;
            }
        }
    }
}

void Ragdolls::lie(Pose& pose, Ragdoll& one, Live& live, const Mat4& matrix) {
    Registry& registry = pose.world.registry();
    for (const Ragdoll::Push& push : one.pushes) {
        live.body->push(push.point, push.impulse);
    }
    one.state = Ragdoll::State::Limp;
    one.resting = live.body->resting();
    if (live.body->bodies().empty()) {
        return; // The null module leaves the pose and the entity alone.
    }

    m_joints.resize(pose.joints.size());
    for (std::size_t joint = 0; joint < pose.joints.size(); ++joint) {
        m_joints[joint] = matrix * pose.joints[joint];
    }
    live.body->pose(m_physics->alpha(), m_joints);

    // The entity goes along, on the ground under the body, so that what follows it, such as a
    // camera, does too, and its character stands up there.
    const auto first = static_cast<std::size_t>(live.first);
    const Vec3 center = position_of(m_joints[first]);
    Vec3 under = center - Vec3{0.0f, live.first_radius, 0.0f};
    if (const auto ground = m_physics->cast_ray(center, Vec3{0.0f, -1.0f, 0.0f}, k_ground_reach,
                                                QueryFilter3D{.layers = m_collides_with})) {
        under = ground->point;
    }
    if (registry.valid(live.owner) && registry.all_of<Transform>(live.owner)) {
        Vec3 moved = under - position_of(matrix);
        if (const Entity parent = parent_of(registry, live.owner); parent != k_no_entity) {
            if (const auto inverse = core::inverse(matrix_now(registry, parent))) {
                moved = core::transform_direction(*inverse, moved);
            }
        }
        registry.get<Transform>(live.owner).position += moved;
    }
    const std::optional<Mat4> inverse = core::inverse(matrix_now(registry, pose.entity));
    if (!inverse.has_value()) {
        return;
    }
    for (std::size_t joint = 0; joint < pose.joints.size(); ++joint) {
        auto over = static_cast<std::int32_t>(joint);
        for (std::size_t steps = 0; over >= 0 && over != live.first && steps < pose.joints.size();
             ++steps) {
            over = pose.skeleton.parents[static_cast<std::size_t>(over)];
        }
        // Those over the first bone stay as the clips have them, with the entity.
        if (over == live.first) {
            pose.joints[joint] = *inverse * m_joints[joint];
        }
    }
    live.lay.assign(pose.joints.begin(), pose.joints.end());

    const Quat turned =
        core::rotation_of(m_joints[first]) * core::conjugate(core::rotation_of(pose.rest[first]));
    one.face_up = core::rotate(turned, Vec3{0.0f, 0.0f, 1.0f}).y > 0.0f;
    Vec3 toward = core::rotate(turned, Vec3{0.0f, 1.0f, 0.0f});
    toward.y = 0.0f;
    if (core::length(toward) > 1e-3f) {
        one.toward = core::normalized(toward);
    }
}

void Ragdolls::rise(Pose& pose, Ragdoll& one, Live& live) {
    if (live.body != nullptr) {
        let_go(live);
        Registry& registry = pose.world.registry();
        if (live.walked && registry.valid(live.owner)) {
            if (Character3D* const character = registry.try_get<Character3D>(live.owner)) {
                character->enabled = true;
            }
        }
        live.rising = one.rise_seconds;
    } else {
        live.rising -= pose.seconds;
    }
    one.resting = false;
    if (live.rising <= 0.0f || live.lay.size() != pose.joints.size()) {
        one.state = Ragdoll::State::Posed;
        live.lay.clear();
        return;
    }
    one.state = Ragdoll::State::Rising;
    const float left = std::clamp(live.rising / one.rise_seconds, 0.0f, 1.0f);
    const float lies = left * left * (3.0f - 2.0f * left);

    // Each joint over its own parent, so that limbs keep their length on the way.
    std::vector<Mat4> clips(pose.joints.begin(), pose.joints.end());
    std::vector<bool> placed(clips.size(), false);
    for (bool more = true; more;) {
        more = false;
        for (std::size_t joint = 0; joint < clips.size(); ++joint) {
            const std::int32_t parent = pose.skeleton.parents[joint];
            const auto over = static_cast<std::size_t>(std::max(parent, 0));
            if (placed[joint] || (parent >= 0 && !placed[over])) {
                continue;
            }
            const auto over_parent = [&](const std::vector<Mat4>& joints) {
                return local_of(parent < 0
                                    ? joints[joint]
                                    : core::inverse(joints[over]).value_or(Mat4{}) * joints[joint]);
            };
            const Local up = over_parent(clips);
            const Local lay = over_parent(live.lay);
            const Mat4 local = core::transform(core::lerp(up.position, lay.position, lies),
                                               core::slerp(up.rotation, lay.rotation, lies),
                                               core::lerp(up.scale, lay.scale, lies));
            pose.joints[joint] = parent < 0 ? local : pose.joints[over] * local;
            placed[joint] = true;
            more = true;
        }
    }
}

void Ragdolls::done(World& world) {
    m_worlds.note(world);
    for (auto it = m_live.begin(); it != m_live.end();) {
        const bool gone = it->first.first == world.id() ? it->second.seen != m_update
                                                        : m_worlds.destroyed(it->first.first);
        if (gone) {
            let_go(it->second);
            it = m_live.erase(it);
        } else {
            ++it;
        }
    }
    m_worlds.prune();
    ++m_update;
}

} // namespace dream::runtime
