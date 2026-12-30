#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/physics3d/physics3d.h"
#include "dream/ragdoll/ragdoll.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/world.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::runtime {

class Animation;
class App;
class Physics3D;
struct Pose;

// A stiff part of a Ragdoll. See ragdoll::Bone.
struct RagdollBone {
    // The joint it hangs from, and where it ends: at another joint, or at a place in its own
    // joint's space. A bone with neither is a ball.
    std::string joint;
    std::string to;
    core::Vec3 end;
    float radius = 0.1f;
    std::optional<core::Vec3> hinge;
    float least = 0.0f;
    float most = 0.0f;
    float swing = 30.0f;
    float twist = 20.0f;
};

// Lets an entity's body go limp and fall (ADR 0184). For an entity with an Animator. In scene
// files, all but the bones optional, each named by its joint:
//
//     [entities.hero.ragdoll]
//     mass = 75.0           # In kilograms, shared among the bones by their size.
//     friction = 0.7
//     stiffness = 0.05      # How hard its joints are to move.
//     rise_seconds = 0.5    # How long it takes from how it lay to its clips again.
//     limp = false
//
//     [entities.hero.ragdoll.bones.thigh_l]
//     to = "shin_l"         # Or end = [0.0, -0.4, 0.0], in the joint's space.
//     radius = 0.08
//     swing = 40.0          # How far it bends any way from how it is at rest, in degrees,
//     twist = 15.0          # and turns around its length.
//
//     [entities.hero.ragdoll.bones.shin_l]
//     to = "foot_l"
//     radius = 0.06
//     hinge = [1.0, 0.0, 0.0]   # Bends only around this axis, in the model's space,
//     least = 0.0               # so many degrees by the right-hand rule.
//     most = 130.0
struct Ragdoll {
    std::vector<RagdollBone> bones;
    float mass = 75.0f;
    float friction = 0.7f;
    float stiffness = 0.05f;
    float rise_seconds = 0.5f;

    // For the game to set: it falls at the next Animation::update, moving on as its clips had it,
    // and rises again once this is false. While it is limp, its clips don't show. A Character3D of
    // the entity, or over it, is off meanwhile, and the entity with it, or else this one, goes
    // along under the body's first bone.
    bool limp = false;

    // Pushes the part nearest to a point in the world, in newton-seconds, if it is limp by then,
    // such as where a blow landed.
    struct Push {
        core::Vec3 point;
        core::Vec3 impulse;
    };
    std::vector<Push> pushes;
    void push(core::Vec3 point, core::Vec3 impulse) {
        pushes.push_back({point, impulse});
    }

    // Set by Ragdolls.
    enum class State : std::uint8_t { Posed, Limp, Rising };
    State state = State::Posed;
    // Whether the limp body has come to rest.
    bool resting = false;
    // How it lies, for the game to choose a clip to get up with: whether the front of its first
    // bone's joint, the model's +Z at rest, looks up, and which way over the ground its top points.
    bool face_up = false;
    core::Vec3 toward{0.0f, 0.0f, 1.0f};
    // If it couldn't be made, after logging why.
    bool failed = false;
};

// Drops bodies with the project's ragdoll module, chosen by its `ragdoll` list in dream.toml, such
// as `ragdoll = ["jointed", "null"]`. Animation::update and Physics3D::step move them once
// initialized:
//
//     on_start:   physics.initialize(app);
//                 animation.initialize(app);
//                 kinematics.initialize(app, animation);          // If any, before this.
//                 ragdolls.initialize(app, animation, physics);   // Before the scene loads.
//
// The physics must outlive this. docs/guides/bodies.md explains it.
class Ragdolls {
public:
    // The layer that limp bodies are in unless set_layers says otherwise. A game that names all 32
    // of its physics3d.layers must call that.
    static constexpr std::uint32_t k_layer = 1u << 31;

    Ragdolls();
    ~Ragdolls();

    Ragdolls(const Ragdolls&) = delete;
    Ragdolls& operator=(const Ragdolls&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app, Animation& animation, Physics3D& physics);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, Animation& animation, Physics3D& physics,
                                                std::unique_ptr<ragdoll::Ragdolls> module);

    // The physics layers of limp bodies from now on, and what they collide with, which can't be
    // themselves: see Physics3D::layers.
    void set_layers(std::uint32_t layers, std::uint32_t collides_with);

private:
    class Adjuster;
    // What is kept for each entity with a Ragdoll.
    struct Live {
        std::unique_ptr<ragdoll::Ragdoll> body;
        Entity owner = k_no_entity;
        // Whether the owner's character was on before it fell.
        bool walked = false;
        std::int32_t first = -1;
        float first_radius = 0.0f;
        // Each joint in the world at the last update, for how fast it moves as it falls.
        std::vector<core::Mat4> before;
        // The pose that it rises from, and how long that has to go.
        std::vector<core::Mat4> lay;
        float rising = 0.0f;
        std::uint64_t seen = 0;
    };

    void adjust(Pose& pose);
    void done(World& world);
    void fall(Pose& pose, Ragdoll& one, Live& live, const core::Mat4& matrix);
    void lie(Pose& pose, Ragdoll& one, Live& live, const core::Mat4& matrix);
    void rise(Pose& pose, Ragdoll& one, Live& live);
    void let_go(Live& live);

    std::unique_ptr<ragdoll::Ragdolls> m_module;
    std::shared_ptr<Adjuster> m_adjuster;
    Physics3D* m_physics = nullptr;
    Subscription m_stepped;
    std::uint32_t m_layers = k_layer;
    std::uint32_t m_collides_with = physics3d::k_all_layers & ~k_layer;
    // By World::id and entity.
    std::map<std::pair<std::uint64_t, std::uint32_t>, Live> m_live;
    WorldLifetimes m_worlds;
    std::uint64_t m_update = 0;
    std::vector<core::Mat4> m_joints;
};

} // namespace dream::runtime
