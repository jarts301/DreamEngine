#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/hit_detection/hit_detection.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class DebugLines;
class Physics3D;
class World;

// A weapon, or anything else that hits as it moves: a sword, a fist, a claw. It is the points
// within `radius` of a line in the entity's own space, usually a blade held with AttachedToJoint.
// It hits nothing until a swing begins, such as at an event of the attack's clip.
struct Weapon {
    // From the hand to the tip.
    core::Vec3 from;
    core::Vec3 to;
    float radius = 0.05f;
    // The groups of HurtBox it hits, a bit each. See Hits::groups.
    std::uint32_t groups = 0xffffffffu;
    // Whoever holds it. By default the topmost of the entity's parents.
    Entity owner = k_no_entity;

    // Begins a swing, which hits each character once.
    void begin() {
        swinging = true;
        ending = false;
        struck.clear();
    }
    // The way it went up to now still counts, in the next Hits::update.
    void end() {
        ending = swinging;
    }

    // Kept by begin, end and Hits.
    bool swinging = false;
    bool ending = false;
    // Whom this swing has hit.
    std::vector<Entity> struck;
    // Where it was in the last update, in the world.
    std::optional<hit_detection::Capsule> before;
};

// A part of a character that weapons can hit, in the entity's own space. One character may have
// many, on its joints, each with a name such as "head".
struct HurtBox {
    core::Vec3 from;
    core::Vec3 to;
    float radius = 0.3f;
    std::string part;
    std::uint32_t groups = 1;
    // The character it belongs to. By default the topmost of the entity's parents.
    Entity owner = k_no_entity;

    // Kept by Hits. Reset it when a character is put somewhere else at once, or it counts as having
    // passed through all between, as a Weapon's would.
    std::optional<hit_detection::Capsule> before;
};

// A weapon hit a character. Also published on the app's event bus.
struct WeaponHit {
    Entity weapon = k_no_entity;
    Entity attacker = k_no_entity;
    // The HurtBox's entity, and the character it belongs to.
    Entity box = k_no_entity;
    Entity victim = k_no_entity;
    std::string part;
    // On the hurt box's surface, and out of it, toward the weapon.
    core::Vec3 point;
    core::Vec3 normal;
};

// Finds whom the world's weapons hit, with the project's hit_detection module (ADR 0162). The whole
// way each weapon went since the last frame counts, so a fast swing skips nobody. Typical use:
//
//     on_start:   hits.initialize(app);   // before loading a scene with weapons
//                 hits.stop_at_walls(&physics, physics.layers({"level"}).value());
//     on_update:  animation.update(*world, seconds);
//                 for (const AnimationEvent& event : animation.events()) {
//                     ... weapon.begin() at "swing_begin", weapon.end() at "swing_end"
//                 }
//                 world->update_transforms();
//                 for (const WeaponHit& hit : hits.update(*world)) {
//                     ... take the victim's health
//                 }
//
// In scene files:
//
//     [entities.sword.weapon]
//     from = [0.0, 0.1, 0.0]
//     to = [0.0, 1.0, 0.0]
//     radius = 0.05
//     groups = ["enemies"]       # Optional: all by default.
//
//     [entities.enemy_head.hurt_box]
//     from = [0.0, 0.0, 0.0]     # `to` is the same unless given, for a ball.
//     radius = 0.15
//     part = "head"
//     groups = ["enemies"]       # Optional: the first by default.
//
// with the groups named in the project's configuration, 32 at most:
//
//     [hit_detection]
//     groups = ["players", "enemies"]
class Hits {
public:
    // Creates the configured hit_detection module, and registers the scene components. Fails if the
    // project lists no module.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<hit_detection::HitDetection> detection);

    // Leaves out what is behind a wall from the weapon's `from`: a body in one of these layers,
    // other than the attacker's and the victim's own. `physics` must outlive this, or be replaced
    // with nullptr, for no walls, as at first.
    void stop_at_walls(const Physics3D* physics,
                       std::uint32_t layers = physics3d::k_all_layers) noexcept {
        m_physics = physics;
        m_walls = layers;
    }

    // Finds the hits since the last call, the earliest first, and publishes each. Call once a
    // frame, after World::update_transforms. They last until the next call.
    std::span<const WeaponHit> update(World& world);

    [[nodiscard]] std::span<const WeaponHit> hits() const noexcept {
        return m_hits;
    }

    // The bits of groups named in the configuration. Fails on an unknown name.
    [[nodiscard]] core::Result<std::uint32_t>
    groups(std::initializer_list<std::string_view> names) const;

    // Hurt boxes, weapons, and in red those that are swinging.
    static void debug_draw(const World& world, DebugLines& lines);

private:
    [[nodiscard]] bool behind_wall(const WeaponHit& hit, core::Vec3 from) const;

    App* m_app = nullptr;
    std::unique_ptr<hit_detection::HitDetection> m_detection;
    const Physics3D* m_physics = nullptr;
    std::uint32_t m_walls = physics3d::k_all_layers;
    std::vector<std::string> m_groups;
    std::vector<WeaponHit> m_hits;
    // Kept to reuse their memory.
    std::vector<hit_detection::Strike> m_strikes;
    std::vector<hit_detection::Target> m_targets;
    std::vector<Entity> m_weapons;
    std::vector<Entity> m_boxes;
    std::vector<hit_detection::Hit> m_found;
};

} // namespace dream::runtime
