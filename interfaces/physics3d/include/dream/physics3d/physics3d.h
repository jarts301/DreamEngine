#pragma once

#include "dream/core/handle.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dream::physics3d {

// 3D rigid-body physics. Units are meters, kilograms and seconds, and +Y is up.
//
// Like the graphics interface, it holds only what can be implemented on every backend. Positions
// are body centers, which are also the centers of their shapes.

struct BodyTag;
struct JointTag;
struct CharacterTag;

using BodyHandle = core::Handle<BodyTag>;
using JointHandle = core::Handle<JointTag>;
using CharacterHandle = core::Handle<CharacterTag>;

// For backends, which keep their own types in a core::HandlePool.
template <typename To, typename From>
[[nodiscard]] constexpr core::Handle<To> handle_cast(core::Handle<From> handle) noexcept {
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

struct BoxShape {
    core::Vec3 half_extents{0.5f, 0.5f, 0.5f};
};

struct SphereShape {
    float radius = 0.5f;
};

// Upright along Y. The total height is 2 * (half_height + radius).
struct CapsuleShape {
    float half_height = 0.5f;
    float radius = 0.5f;
};

// The smallest shape without hollows that holds every point, such as a rock or a wedge. At least
// four points, not all in one plane. Backends may leave out points that hardly change it. Only for
// backends with Features::level_shapes.
struct ConvexShape {
    // Shared, as bodies' descriptions are copied. The points are around the body's position.
    std::shared_ptr<const std::vector<core::Vec3>> points;
};

struct TriangleMesh {
    std::vector<core::Vec3> vertices;
    // Three per triangle, counterclockwise as seen from its front.
    std::vector<std::uint32_t> indices;
};

// Any surface, such as a level's floors and walls, for bodies that aren't dynamic. It has no
// inside, so give it thickness where something fast could pass through. Only for backends with
// Features::level_shapes.
struct MeshShape {
    // The vertices are around the body's position.
    std::shared_ptr<const TriangleMesh> mesh;
};

using Shape = std::variant<BoxShape, SphereShape, CapsuleShape, ConvexShape, MeshShape>;

// Layers say what collides with what, as bits: up to 32 of them, which the game names. A body is in
// one or more, and collides with some. Two bodies collide if each collides with a layer the other
// is in.
inline constexpr std::uint32_t k_default_layer = 1;
inline constexpr std::uint32_t k_all_layers = 0xFFFF'FFFF;

// Static bodies never move. Kinematic bodies move only as told, and push dynamic bodies without
// being pushed back. Dynamic bodies are simulated.
enum class MotionType : std::uint8_t { Static, Kinematic, Dynamic };

struct BodyDesc {
    Shape shape;
    MotionType motion = MotionType::Dynamic;
    core::Vec3 position;
    core::Quat rotation;
    core::Vec3 linear_velocity;
    core::Vec3 angular_velocity;

    // For dynamic bodies. Rotational inertia follows from the shape.
    float mass = 1.0f;
    float friction = 0.5f;
    float restitution = 0.0f;
    float linear_damping = 0.05f;
    float angular_damping = 0.05f;
    float gravity_scale = 1.0f;

    // A sensor reports contacts but doesn't collide.
    bool is_sensor = false;

    // Stops fast, small bodies from passing through thin ones, at some cost.
    bool continuous_collision = false;

    // Only for backends with Features::layers.
    std::uint32_t layers = k_default_layer;
    std::uint32_t collides_with = k_all_layers;

    // Returned with contacts and queries. The runtime stores the entity here.
    std::uint64_t user_data = 0;
};

struct BodyState {
    core::Vec3 position;
    core::Quat rotation;
    core::Vec3 linear_velocity;
    core::Vec3 angular_velocity;

    // A body at rest is put to sleep, and wakes when something touches or moves it.
    bool is_awake = true;
};

// Keeps both bodies' relative position and rotation as they are when the joint is created.
struct FixedJoint {};

// Keeps a point of both bodies together, letting them rotate freely around it.
struct PointJoint {
    core::Vec3 anchor;
};

// Lets the bodies rotate around one axis through `anchor`, optionally between two angles. The angle
// is body_a's rotation relative to body_b (or the world) around `axis`, by the right-hand rule,
// and is zero when the joint is created.
struct HingeJoint {
    core::Vec3 anchor;
    core::Vec3 axis{0.0f, 1.0f, 0.0f};
    std::optional<float> min_angle_radians;
    std::optional<float> max_angle_radians;
};

// Keeps the distance between two points, one on each body, within a range.
struct DistanceJoint {
    core::Vec3 anchor_a;
    core::Vec3 anchor_b;
    float min_distance = 0.0f;
    float max_distance = 1.0f;
};

// Keeps a point of both bodies together, and lets body_a swing and twist against body_b only so
// far, such as an arm in its shoulder. Each body has a frame, whose X axis is the one it twists
// around, such as along the arm. The joint is in its middle where both frames agree, which needn't
// be how the bodies are when it is created. Only for backends with Features::swing_twist.
struct SwingTwistJoint {
    core::Vec3 anchor;
    core::Quat frame_a;
    core::Quat frame_b;
    // How far the X axes may part. 0 only twists, as an elbow does around the axis across it.
    float swing_radians = 0.5f;
    // By the right-hand rule around X, from -pi to 0 and from 0 to pi.
    float min_twist_radians = -0.3f;
    float max_twist_radians = 0.3f;
    // How hard it is to move, in newton-meters, so that a limp body comes to rest.
    float friction = 0.0f;
};

using JointType = std::variant<FixedJoint, PointJoint, HingeJoint, DistanceJoint, SwingTwistJoint>;

// Anchors and axes are in world space, at the moment the joint is created.
struct JointDesc {
    BodyHandle body_a;

    // An invalid handle attaches body_a to the world.
    BodyHandle body_b;
    JointType type;
};

struct RayHit {
    BodyHandle body;
    std::uint64_t user_data = 0;
    core::Vec3 point;
    core::Vec3 normal;
    float distance = 0.0f;
};

// What a query leaves out.
struct QueryFilter {
    // Only bodies in one of these layers are found.
    std::uint32_t layers = k_all_layers;

    // A body not to find, such as the one that the query starts inside.
    BodyHandle ignore;
};

// What a backend can do beyond the basics that all of them have.
struct Features {
    bool level_shapes = false; // ConvexShape and MeshShape.
    bool layers = false;       // BodyDesc::layers and collides_with, and QueryFilter::layers.
    bool shape_casts = false;  // cast_shape, and QueryFilter in cast_ray_filtered.
    bool characters = false;   // create_character and the functions after it.
    bool swing_twist = false;  // SwingTwistJoint.
};

// A person or a creature that walks: an upright capsule that goes where it is told, slides along
// walls, and climbs steps and slopes. It isn't simulated like a body, so it never tips over or
// bounces, but it pushes dynamic bodies, and they rest against it.
struct CharacterDesc {
    CapsuleShape shape{.half_height = 0.6f, .radius = 0.3f};

    // The lowest point of the capsule: where its feet are, unlike a body's position.
    core::Vec3 position;

    // It can stand on slopes up to this steep, and slides down steeper ones.
    float max_slope_radians = 0.87f;

    // The highest step it walks up, and down, without a jump.
    float step_height = 0.4f;

    // How heavy it is on what it stands on, and how hard it pushes, in newtons.
    float mass = 70.0f;
    float push_force = 200.0f;

    std::uint32_t layers = k_default_layer;
    std::uint32_t collides_with = k_all_layers;

    // As a body's.
    std::uint64_t user_data = 0;
};

struct CharacterState {
    enum class Ground : std::uint8_t {
        InAir,
        Standing,
        Sliding, // On something steeper than it can stand on.
    };

    core::Vec3 position;
    // How it really moved in the last move, which walls and steps change.
    core::Vec3 velocity;

    Ground ground = Ground::InAir;
    // Of what it stands on or slides down.
    core::Vec3 ground_normal{0.0f, 1.0f, 0.0f};
    core::Vec3 ground_velocity;

    // The kinematic body that stands for it, which contacts and queries report. Its position is the
    // character's, so its lowest point. It goes where the character does, and goes away with it;
    // the functions that change bodies ignore it.
    BodyHandle body;
};

struct ContactEvent {
    enum class Kind : std::uint8_t { Began, Ended };

    Kind kind = Kind::Began;
    BodyHandle body_a;
    BodyHandle body_b;
    std::uint64_t user_data_a = 0;
    std::uint64_t user_data_b = 0;

    // Only set for Began: a point where the bodies touch, and the direction from a to b.
    core::Vec3 point;
    core::Vec3 normal;
};

// The rules every backend applies in create_body, kept here so that backends agree.
namespace detail {

[[nodiscard]] inline bool is_positive(float value) noexcept {
    return value > 0.0f && std::isfinite(value);
}

[[nodiscard]] inline bool is_finite(core::Vec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] inline bool all_finite(const std::vector<core::Vec3>& points) noexcept {
    for (const core::Vec3 point : points) {
        if (!is_finite(point)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool is_valid_shape(const Shape& shape) noexcept {
    if (const auto* box = std::get_if<BoxShape>(&shape)) {
        const core::Vec3 size = box->half_extents;
        return is_positive(size.x) && is_positive(size.y) && is_positive(size.z);
    }
    if (const auto* sphere = std::get_if<SphereShape>(&shape)) {
        return is_positive(sphere->radius);
    }
    if (const auto* capsule = std::get_if<CapsuleShape>(&shape)) {
        return is_positive(capsule->radius) && capsule->half_height >= 0.0f &&
               std::isfinite(capsule->half_height);
    }
    if (const auto* convex = std::get_if<ConvexShape>(&shape)) {
        return convex->points != nullptr && convex->points->size() >= 4 &&
               all_finite(*convex->points);
    }
    const auto& triangles = std::get<MeshShape>(shape).mesh;
    if (triangles == nullptr || triangles->indices.empty() || triangles->indices.size() % 3 != 0 ||
        !all_finite(triangles->vertices)) {
        return false;
    }
    for (const std::uint32_t index : triangles->indices) {
        if (index >= triangles->vertices.size()) {
            return false;
        }
    }
    return true;
}

} // namespace detail

[[nodiscard]] inline core::Result<void> validate(const BodyDesc& desc) {
    const auto invalid = [](const char* message) {
        return core::Error{core::ErrorCode::InvalidArgument, std::string(message)};
    };
    if (!detail::is_valid_shape(desc.shape)) {
        return invalid("A body's shape needs positive, finite sizes, or points and triangles");
    }
    if (desc.motion == MotionType::Dynamic && std::holds_alternative<MeshShape>(desc.shape)) {
        return invalid("A dynamic body can't be a mesh: use a convex shape, or make it static");
    }
    if (!(std::isfinite(desc.position.x) && std::isfinite(desc.position.y) &&
                            std::isfinite(desc.position.z))) {
        return invalid("A body's position must be finite");
    }
    if (desc.motion == MotionType::Dynamic && !detail::is_positive(desc.mass)) {
        return invalid("A dynamic body needs a positive mass");
    }
    if (!(desc.friction >= 0.0f) || !(desc.restitution >= 0.0f && desc.restitution <= 1.0f) ||
        !(desc.linear_damping >= 0.0f) || !(desc.angular_damping >= 0.0f)) {
        return invalid("Friction and damping can't be negative, and restitution must be 0 to 1");
    }
    return {};
}

[[nodiscard]] inline core::Result<void> validate(const CharacterDesc& desc) {
    const auto invalid = [](const char* message) {
        return core::Error{core::ErrorCode::InvalidArgument, std::string(message)};
    };
    if (!detail::is_valid_shape(desc.shape)) {
        return invalid("A character needs a positive, finite radius and height");
    }
    if (!detail::is_finite(desc.position)) {
        return invalid("A character's position must be finite");
    }
    if (!(desc.max_slope_radians >= 0.0f && desc.max_slope_radians < core::k_pi / 2.0f)) {
        return invalid("A character's steepest slope must be from 0 to less than 90 degrees");
    }
    if (!(desc.step_height >= 0.0f) || !std::isfinite(desc.step_height) ||
        !detail::is_positive(desc.mass) || !(desc.push_force >= 0.0f)) {
        return invalid("A character needs a positive mass, and a step height and push force of 0 "
                       "or more");
    }
    return {};
}

// One simulated space. Not thread-safe: call everything from one thread. Handles that no longer
// exist are ignored by every function that takes one.
class PhysicsWorld {
public:
    static constexpr std::string_view k_module_interface = "physics3d";

    virtual ~PhysicsWorld() = default;

    virtual void set_gravity(core::Vec3 gravity) = 0;
    [[nodiscard]] virtual core::Vec3 gravity() const = 0;

    // Fails if the description is invalid, such as a shape with a zero size.
    [[nodiscard]] virtual core::Result<BodyHandle> create_body(const BodyDesc& desc) = 0;

    // Also destroys the joints attached to the body.
    virtual void destroy_body(BodyHandle body) = 0;

    [[nodiscard]] virtual std::optional<BodyState> body_state(BodyHandle body) const = 0;

    // Moves a body instantly, without affecting what it passes through. Mainly for spawning.
    virtual void set_transform(BodyHandle body, core::Vec3 position, core::Quat rotation) = 0;

    // Moves a kinematic body so it arrives at the target by the end of the next step, pushing dynamic
    // bodies out of its way.
    virtual void move_kinematic(BodyHandle body, core::Vec3 position, core::Quat rotation,
                                float step_seconds) = 0;

    virtual void set_linear_velocity(BodyHandle body, core::Vec3 velocity) = 0;
    virtual void set_angular_velocity(BodyHandle body, core::Vec3 velocity) = 0;

    // A force acts over the next step; an impulse changes velocity at once. Both wake the body.
    virtual void add_force(BodyHandle body, core::Vec3 force) = 0;
    virtual void add_impulse(BodyHandle body, core::Vec3 impulse) = 0;

    // Fails if a body doesn't exist, or the joint is invalid.
    [[nodiscard]] virtual core::Result<JointHandle> create_joint(const JointDesc& desc) = 0;
    virtual void destroy_joint(JointHandle joint) = 0;

    // Advances the simulation. Call with a fixed step for results that don't depend on frame rate.
    virtual void step(float step_seconds) = 0;

    // The contacts that began or ended during the last step, in no particular order.
    [[nodiscard]] virtual std::span<const ContactEvent> contact_events() const = 0;

    // The closest hit along `direction` (which needn't be normalized) within `max_distance`.
    // Sensors are not hit.
    [[nodiscard]] virtual std::optional<RayHit> cast_ray(core::Vec3 origin, core::Vec3 direction,
                                                         float max_distance) const = 0;

    // Replaces `bodies` with every body whose shape overlaps `shape`, which is any but a
    // mesh, placed at the given position.
    virtual void overlap(const Shape& shape, core::Vec3 position, core::Quat rotation,
                         std::vector<BodyHandle>& bodies) const = 0;

    // Characters' bodies count too.
    [[nodiscard]] virtual std::size_t body_count() const = 0;

    // Works a convex or mesh shape out ahead, which takes long for a large one, so that creating
    // bodies with it doesn't. Any thread may call it, at any time (ADR 0170). It is kept while the
    // points or the mesh are; a shape that isn't valid is left for create_body to refuse.
    virtual void prepare_shape(const Shape& /*shape*/) const {}

    // --- Optional, for backends whose features() say so (ADR 0158) ---

    [[nodiscard]] virtual Features features() const {
        return {};
    }

    // As cast_ray, leaving out what `filter` does. Without the feature, it finds nothing.
    [[nodiscard]] virtual std::optional<RayHit>
    cast_ray_filtered(core::Vec3 /*origin*/, core::Vec3 /*direction*/, float /*max_distance*/,
                      const QueryFilter& /*filter*/) const {
        return std::nullopt;
    }

    // Moves `shape` from `position` along `direction` (which needn't be normalized), up to
    // `max_distance`, and returns the first body it meets: where they touch, the surface's normal
    // there, and how far the shape got, which is 0 if they overlap at the start. Any shape but a
    // mesh. Sensors are not hit.
    [[nodiscard]] virtual std::optional<RayHit>
    cast_shape(const Shape& /*shape*/, core::Vec3 /*position*/, core::Quat /*rotation*/,
               core::Vec3 /*direction*/, float /*max_distance*/,
               const QueryFilter& /*filter*/) const {
        return std::nullopt;
    }

    [[nodiscard]] virtual core::Result<CharacterHandle>
    create_character(const CharacterDesc& /*desc*/) {
        return core::Error{core::ErrorCode::Unknown, "This physics module has no characters"};
    }
    virtual void destroy_character(CharacterHandle /*character*/) {}

    [[nodiscard]] virtual std::optional<CharacterState>
    character_state(CharacterHandle /*character*/) const {
        return std::nullopt;
    }

    // Moves a character for one step at `velocity`, in the world, against the bodies as they are
    // now: call it before step, after moving kinematic bodies. The velocity is all there is: the
    // caller adds gravity's pull while it is in the air, and the ground's velocity while it isn't.
    // It stays on the ground down steps and slopes unless the velocity takes it up.
    virtual void move_character(CharacterHandle /*character*/, core::Vec3 /*velocity*/,
                                float /*step_seconds*/) {}

    // Puts it somewhere at once.
    virtual void set_character_position(CharacterHandle /*character*/, core::Vec3 /*position*/) {}

    // Changes its size, such as to crouch, leaving its feet where they are. False, changing
    // nothing, if it doesn't fit, such as under a low ceiling.
    [[nodiscard]] virtual bool set_character_shape(CharacterHandle /*character*/,
                                                   const CapsuleShape& /*shape*/) {
        return false;
    }
};

} // namespace dream::physics3d
