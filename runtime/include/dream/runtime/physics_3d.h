#pragma once

#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/world.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
class EventBus;

// Gives an entity a body in the Physics3D attached to its world. The body starts at the entity's
// Transform, which must be relative to the world: entities with a Parent are refused. Then:
//
// - Dynamic bodies move the Transform.
// - Kinematic bodies follow the Transform, which the game moves.
// - Static bodies stay where they started. Physics3D::teleport moves one.
//
// The Transform's scale doesn't affect the shape. Changing `desc` once the body exists has no
// effect; replace the component to rebuild the body. desc.position, rotation and user_data are
// filled in by Physics3D.
struct RigidBody3D {
    physics3d::BodyDesc desc;

    // Set by Physics3D once the body exists.
    physics3d::BodyHandle body;

    // Set by Physics3D if the body couldn't be created, after logging why.
    bool failed = false;
};

// Joins this entity's body to the `connected` entity's body, or to the world without one. Both
// entities need a RigidBody3D. Anchors and the axis are in this entity's own space, except
// `connected_anchor`, which is in the connected entity's space, or the world's without one.
struct Joint3D {
    enum class Type : std::uint8_t { Fixed, Point, Hinge, Distance };

    Type type = Type::Point;
    Entity connected = k_no_entity;
    core::Vec3 anchor;

    // Hinge only. Angles are of this entity relative to the connected one; see physics3d.h.
    core::Vec3 axis{0.0f, 1.0f, 0.0f};
    std::optional<float> min_angle_radians;
    std::optional<float> max_angle_radians;

    // Distance only.
    core::Vec3 connected_anchor;
    float min_distance = 0.0f;
    float max_distance = 1.0f;

    // Set by Physics3D.
    physics3d::JointHandle joint;
    bool failed = false;
};

// Lets an entity walk (ADR 0158): Physics3D moves it against the level, up and down steps and
// slopes, and along walls. Its Transform's position is where its feet are, and must be relative to
// the world, as a body's. The game sets `walk` and `jump`, and turns the entity as it likes, which
// the physics doesn't look at. An entity has this or a RigidBody3D, not both.
//
// Contacts, rays and overlaps find it by its entity, as if it had a body.
struct Character3D {
    // How big it is and what it can climb. As with RigidBody3D, `desc` is read as the character is
    // made, and position and user_data are filled in. Physics3D::resize_character changes its size.
    physics3d::CharacterDesc desc;

    // Where it wants to go along the ground, in meters per second. Its y is ignored.
    core::Vec3 walk;

    // The speed to jump up with at the next step, if it stands on something then. Physics3D sets it
    // back to 0 either way. A jump rises jump * jump / (2 * gravity) meters.
    float jump = 0.0f;

    // How quickly it reaches the speed it wants, in meters per second, each second. Less in the
    // air, where it can hardly change its way.
    float acceleration = 40.0f;
    float air_acceleration = 8.0f;
    float gravity_scale = 1.0f;

    // Without it, it isn't in the physics and stays where it is, such as while its body lies limp
    // (Ragdolls). It is made again where its Transform is then.
    bool enabled = true;

    // Set by Physics3D each step. `velocity` is how it really moved, for its animations.
    core::Vec3 velocity;
    physics3d::CharacterState::Ground ground = physics3d::CharacterState::Ground::InAir;
    core::Vec3 ground_normal{0.0f, 1.0f, 0.0f};

    // Set by Physics3D once it exists, or if it couldn't be made, after logging why.
    physics3d::CharacterHandle character;
    bool failed = false;

    [[nodiscard]] bool stands() const noexcept {
        return ground == physics3d::CharacterState::Ground::Standing;
    }
};

// Published on the App's event bus from Physics3D::step. For a contact that ended because an
// entity was destroyed, that entity no longer exists.
struct Contact3D {
    physics3d::ContactEvent::Kind kind = physics3d::ContactEvent::Kind::Began;
    Entity a = k_no_entity;
    Entity b = k_no_entity;

    // Only set when a contact begins: a point where they touch, and the direction from a to b.
    core::Vec3 point;
    core::Vec3 normal;
};

struct RayHit3D {
    Entity entity = k_no_entity;
    core::Vec3 point;
    core::Vec3 normal;
    float distance = 0.0f;
};

// What Physics3D's queries leave out.
struct QueryFilter3D {
    // Only bodies in one of these layers are found. See Physics3D::layers.
    std::uint32_t layers = physics3d::k_all_layers;
    // An entity not to find, such as the one that looks or shoots.
    Entity ignore = k_no_entity;
};

class Physics3D;

// Published on the App's event bus from each Physics3D::step, once bodies have moved and before its
// contacts, for what keeps bodies of its own in the backend.
struct PhysicsStepped3D {
    const Physics3D* physics = nullptr;
    float seconds = 0.0f;
};

// The interpolation state Physics3D keeps on each moving entity.
struct PhysicsPose3D {
    core::Vec3 previous_position;
    core::Quat previous_rotation;
    core::Vec3 position;
    core::Quat rotation;
};

// Connects a World's entities to a physics3d backend. Typical use:
//
//     on_start:          physics.initialize(app); world = load scene; physics.attach(world.get());
//     on_fixed_update:   physics.step(step_seconds);
//     on_update:         physics.update_transforms(app.fixed_step_alpha());
//     world->update_transforms(); on_render:         physics.debug_draw(renderer.debug_lines()); //
//     Optional.
//
// initialize also lets scene files use the components "rigid_body" and "joint":
//
//     [entities.crate.rigid_body]
//     motion = "dynamic"            # "static", "kinematic" or "dynamic" (the default).
//     shape = "box"                 # "box" (the default), "sphere", "capsule", "convex" or "mesh".
//     half_extents = [0.5, 0.5, 0.5]  # Box.
//     radius = 0.5                  # Sphere and capsule.
//     half_height = 0.5             # Capsule.
//     model = "assets:/models/level.glb"  # Convex and mesh: all of the model's triangles, or the
//                                   # smallest shape without hollows around them. A mesh can't be
//                                   # dynamic.
//     mass = 1.0                    # These are all optional. See physics3d::BodyDesc.
//     friction = 0.5
//     restitution = 0.0
//     linear_damping = 0.05
//     angular_damping = 0.05
//     gravity_scale = 1.0
//     velocity = [0.0, 0.0, 0.0]
//     angular_velocity = [0.0, 0.0, 0.0]
//     sensor = false
//     continuous = false
//     layers = ["default"]          # What it is in, from the layers below.
//     collides_with = ["default"]   # What it collides with: everything, if absent.
//
//     [entities.hero.character]     # Lets it walk: see Character3D. All optional.
//     radius = 0.3
//     height = 1.8
//     step_height = 0.4
//     max_slope = 50.0              # Degrees.
//     mass = 70.0
//     push_force = 200.0            # Newtons.
//     acceleration = 40.0
//     air_acceleration = 8.0
//     gravity_scale = 1.0
//     layers = ["default"]
//     collides_with = ["default"]
//
//     [entities.door.joint]
//     type = "hinge"                # "fixed", "point" (the default), "hinge" or "distance".
//     connected = "frame"           # Optional. Without it, the joint holds onto the world.
//     anchor = [0.0, 0.0, 0.0]
//     axis = [0.0, 1.0, 0.0]        # Hinge.
//     min_angle = -90.0             # Hinge, optional, in degrees.
//     max_angle = 90.0
//     connected_anchor = [0.0, 0.0, 0.0]  # Distance.
//     min_distance = 0.0            # Distance.
//     max_distance = 1.0
//
// The backend comes from the project configuration's physics3d list, and the starting gravity from
//
//     [physics3d]
//     gravity = [0.0, -9.81, 0.0]
//     layers = ["default", "characters", "debris"]  # Optional, up to 32. What names no layer is in
//                                                   # the first.
//
// Characters, convex and mesh shapes, and layers need a backend that has them, as `jolt` does: see
// features().
class Physics3D {
public:
    Physics3D() = default;
    ~Physics3D();

    Physics3D(const Physics3D&) = delete;
    Physics3D& operator=(const Physics3D&) = delete;

    // Creates the configured backend. Call once, before loading scenes that use these components.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given backend, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<physics3d::PhysicsWorld> backend);

    // Simulates `world` from now on, and removes the bodies of the world simulated before. Call
    // with nullptr, or another world, before destroying the attached world.
    void attach(World* world);

    [[nodiscard]] World* world() const noexcept {
        return m_world;
    }

    // Creates and removes bodies and joints to match the components, then advances the
    // simulation and publishes contacts. Call from Game::on_fixed_update.
    void step(float step_seconds);

    // Moves the Transform of every dynamic body to its pose `alpha` of the way from the previous
    // step to the latest, so motion looks smooth at any frame rate. Call before drawing, with
    // App::fixed_step_alpha, and then World::update_transforms.
    void update_transforms(float alpha);

    // Outlines every body, colored by kind, and marks where contacts began in the last step.
    void debug_draw(DebugLines& lines) const;

    [[nodiscard]] std::optional<physics3d::BodyState> body_state(Entity entity) const;
    void add_force(Entity entity, core::Vec3 force);
    void add_impulse(Entity entity, core::Vec3 impulse);
    void set_linear_velocity(Entity entity, core::Vec3 velocity);
    void set_angular_velocity(Entity entity, core::Vec3 velocity);

    // Moves a body and its Transform at once, without interpolating from where it was.
    void teleport(Entity entity, core::Vec3 position, core::Quat rotation);

    // Changes a character's height and radius, such as to crouch, leaving its feet where they are.
    // False, changing nothing, if it doesn't fit there, or the entity isn't a character.
    [[nodiscard]] bool resize_character(Entity entity, float radius, float height);

    [[nodiscard]] std::optional<RayHit3D> cast_ray(core::Vec3 origin, core::Vec3 direction,
                                                   float max_distance) const;
    [[nodiscard]] std::optional<RayHit3D> cast_ray(core::Vec3 origin, core::Vec3 direction,
                                                   float max_distance,
                                                   const QueryFilter3D& filter) const;

    // The first body that `shape` meets as it moves from `position` along `direction`, up to
    // `max_distance`, and how far it got. See physics3d::PhysicsWorld::cast_shape.
    [[nodiscard]] std::optional<RayHit3D> cast_shape(const physics3d::Shape& shape,
                                                     core::Vec3 position, core::Quat rotation,
                                                     core::Vec3 direction, float max_distance,
                                                     const QueryFilter3D& filter = {}) const;

    // The named layers' bits, for QueryFilter3D and the descriptions of bodies. Fails for a name
    // that isn't in the configuration's physics3d.layers.
    [[nodiscard]] core::Result<std::uint32_t>
    layers(std::initializer_list<std::string_view> names) const;

    // What the backend can do beyond the basics. Nothing before initialize.
    [[nodiscard]] physics3d::Features features() const;

    // Replaces `entities` with those whose bodies overlap `shape` at the given place.
    void overlap(const physics3d::Shape& shape, core::Vec3 position, core::Quat rotation,
                 std::vector<Entity>& entities) const;

    void set_gravity(core::Vec3 gravity);

    // Has rays and overlaps find an entity by a body made with the backend and not by this, such
    // as a part of a ragdoll, until it is disclaimed or another world is attached.
    void claim(physics3d::BodyHandle body, Entity entity);
    void disclaim(physics3d::BodyHandle body);

    // How far between the last two steps update_transforms last showed the world.
    [[nodiscard]] float alpha() const noexcept {
        return m_alpha;
    }

    // Null until initialized.
    [[nodiscard]] physics3d::PhysicsWorld* backend() noexcept {
        return m_backend.get();
    }

private:
    void remove_stale();
    void create_bodies();
    void create_joints();
    void create_characters();
    void move_characters(float step_seconds);
    [[nodiscard]] physics3d::BodyHandle body_of(Entity entity) const;
    [[nodiscard]] physics3d::BodyHandle body_to_ignore(Entity entity) const;
    [[nodiscard]] Entity entity_of(physics3d::BodyHandle body) const;
    void clear();

    std::unique_ptr<physics3d::PhysicsWorld> m_backend;
    EventBus* m_events = nullptr;
    World* m_world = nullptr;
    float m_alpha = 1.0f;

    std::unordered_map<Entity, physics3d::BodyHandle> m_bodies;
    std::unordered_map<std::uint64_t, Entity> m_entities;
    struct TrackedJoint {
        physics3d::JointHandle joint;
        physics3d::BodyHandle body_a;
        physics3d::BodyHandle body_b;
    };

    std::unordered_map<Entity, TrackedJoint> m_joints;

    struct TrackedCharacter {
        physics3d::CharacterHandle character;
        physics3d::BodyHandle body;
        // What it was last told, which walls don't change, so it keeps its pace past them.
        core::Vec3 velocity;
        // For update_transforms, as a body's pose.
        core::Vec3 previous_position;
        core::Vec3 position;
    };

    std::unordered_map<Entity, TrackedCharacter> m_characters;
    std::vector<std::string> m_layers{"default"};
    std::vector<core::Vec3> m_contact_points;
    // Reused by each step, so contacts allocate nothing once it has grown.
    std::vector<Contact3D> m_contacts;
};

} // namespace dream::runtime
