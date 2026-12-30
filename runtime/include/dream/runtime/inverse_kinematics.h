#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/inverse_kinematics/inverse_kinematics.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dream::runtime {

class Animation;
class App;
class Physics3D;
struct Pose;

// Puts the feet of an entity's model on what is under them, such as stairs and slopes, and lowers
// its hips so that the lowest one reaches (ADR 0183). For an entity with an Animator, whose model
// stands on its own y = 0. In scene files, all but `joints` optional:
//
//     [entities.hero.legs]
//     joints = ["thigh_l", "shin_l", "foot_l",  "thigh_r", "shin_r", "foot_r"]   # Three a leg.
//     hips = ""             # The joint to lower. Empty: the one that the first leg hangs from.
//     knees = [0.0, 0.0, 1.0]   # Which way they bend, in the model's space.
//     up = 0.4              # How far over and under itself a foot finds ground, in meters.
//     down = 0.4
//     tilt = 35.0           # The most that a foot turns to lie on a slope, in degrees.
//     speed = 14.0          # How quickly feet follow the ground. More is quicker.
//     enabled = true
struct Legs {
    std::vector<std::string> joints;
    std::string hips;
    core::Vec3 knees{0.0f, 0.0f, 1.0f};
    float up = 0.4f;
    float down = 0.4f;
    float tilt = 35.0f;
    float speed = 14.0f;
    // Eases in and out as it changes. For the game to turn off, such as while it climbs.
    bool enabled = true;
    // Whether it stands on something, for an entity without a Character3D of its own or over it.
    // One in the air leaves its legs to its clips.
    bool stands = true;

    // Set by InverseKinematics, in the model's space.
    struct Foot {
        float rise = 0.0f;
        core::Vec3 normal{0.0f, 1.0f, 0.0f};
        bool found = false;
    };
    std::vector<Foot> feet;
    float hips_moved = 0.0f;
    float weight = 0.0f;
    float in_air = 0.0f; // In seconds.
    bool started = false;
    // If the model has no such joints, after logging it.
    bool failed = false;
};

// Turns the head of an entity's model, and what is under it, to look at something (ADR 0183). In
// scene files, all but `joints` optional:
//
//     [entities.hero.look_at]
//     joints = ["chest", "head"]    # From the lowest up.
//     shares = [0.3, 0.7]           # How much of the turn each takes. Evenly, if absent.
//     target = "lamp"               # An entity. Without one, the point.
//     point = [0.0, 0.0, 0.0]       # From the entity, in its space, or in the world.
//     eyes = [0.0, 0.1, 0.1]        # In the last joint's space.
//     facing = [0.0, 0.0, 1.0]      # Which way the model looks at rest.
//     most = 70.0                   # How far it turns, in degrees.
//     gives_up = 110.0              # Farther around than this, it doesn't try.
//     speed = 6.0                   # How quickly it turns. More is quicker.
//     enabled = true
struct LookAt {
    std::vector<std::string> joints;
    std::vector<float> shares;
    Entity target = k_no_entity;
    core::Vec3 point;
    core::Vec3 eyes{0.0f, 0.1f, 0.1f};
    core::Vec3 facing{0.0f, 0.0f, 1.0f};
    float most = 70.0f;
    float gives_up = 110.0f;
    float speed = 6.0f;
    // Eases in and out as it changes.
    bool enabled = true;

    // Set by InverseKinematics: which way it looks now, in the model's space, and how far it goes
    // with that and not with its clips.
    core::Vec3 looking;
    float weight = 0.0f;
    bool started = false;
    bool failed = false;
};

// Fits poses to where they are with the project's inverse_kinematics module, chosen by its
// `inverse_kinematics` list in dream.toml, such as `inverse_kinematics = ["analytic", "null"]`.
// Animation::update calls it once initialized:
//
//     on_start:   animation.initialize(app);
//                 kinematics.initialize(app, animation);     // Before the scene loads.
//                 kinematics.set_physics(&physics);          // For legs, which need the ground.
//
// docs/guides/bodies.md explains it.
class InverseKinematics {
public:
    InverseKinematics();
    ~InverseKinematics();

    InverseKinematics(const InverseKinematics&) = delete;
    InverseKinematics& operator=(const InverseKinematics&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app, Animation& animation);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void>
    initialize(App& app, Animation& animation,
               std::unique_ptr<inverse_kinematics::InverseKinematics> module);

    // Where feet find ground, and in which physics layers. Without layers, all but the one that
    // Ragdolls puts bodies in. The physics must outlive this, or be null.
    void set_physics(const Physics3D* physics,
                     std::uint32_t ground = physics3d::k_all_layers & ~(1u << 31));

private:
    class Adjuster;
    void adjust(Pose& pose);
    void place(Pose& pose, Legs& legs);
    void turn(Pose& pose, LookAt& look);

    std::unique_ptr<inverse_kinematics::InverseKinematics> m_module;
    std::shared_ptr<Adjuster> m_adjuster;
    const Physics3D* m_physics = nullptr;
    std::uint32_t m_ground = physics3d::k_all_layers;
};

} // namespace dream::runtime
