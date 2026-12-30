#include "dream/core/handle.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/physics3d/physics3d.h"

// Jolt.h must come first.
#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dream::modules {
namespace {

using namespace physics3d;

// --- Process-wide setup -------------------------------------------------------------------------

void trace(const char* format, ...) {
    char message[1024];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    DREAM_LOG_INFO("Jolt: {}", message);
}

#ifdef JPH_ENABLE_ASSERTS
bool assert_failed(const char* expression, const char* message, const char* file,
                   JPH::uint line) {
    DREAM_LOG_ERROR("Jolt assertion '{}' failed at {}:{}: {}", expression, file, line,
                    message != nullptr ? message : "");
    return true;
}
#endif

// Jolt's type registry and allocator are global, so they live as long as any world does.
std::mutex g_jolt_mutex;
int g_jolt_users = 0;

void acquire_jolt() {
    const std::lock_guard lock(g_jolt_mutex);
    if (g_jolt_users++ == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = &trace;
        JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = &assert_failed;)
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
}

void release_jolt() {
    const std::lock_guard lock(g_jolt_mutex);
    if (--g_jolt_users == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

// The first base of every world, so the global state exists before the world's members are built
// and outlives them.
class JoltUser {
public:
    JoltUser() {
        acquire_jolt();
    }
    ~JoltUser() {
        release_jolt();
    }
    JoltUser(const JoltUser&) = delete;
    JoltUser& operator=(const JoltUser&) = delete;
};

// --- Collision layers ---------------------------------------------------------------------------

// The interface's layers, kept in each body's collision group: its layers as the group, and those
// it collides with as the subgroup. Only bodies that aren't in the default layer alone, colliding
// with everything, have one, so the others are tested as quickly as Jolt can.
struct LayerBits {
    std::uint32_t layers = k_default_layer;
    std::uint32_t collides_with = k_all_layers;

    [[nodiscard]] bool is_default() const {
        return layers == k_default_layer && collides_with == k_all_layers;
    }
};

LayerBits layers_of(const JPH::CollisionGroup& group) {
    return group.GetGroupFilter() == nullptr ? LayerBits{}
                                             : LayerBits{group.GetGroupID(), group.GetSubGroupID()};
}

bool layers_collide(LayerBits a, LayerBits b) {
    return (a.layers & b.collides_with) != 0 && (b.layers & a.collides_with) != 0;
}

class LayerFilter final : public JPH::GroupFilter {
public:
    bool CanCollide(const JPH::CollisionGroup& a, const JPH::CollisionGroup& b) const override {
        return layers_collide(layers_of(a), layers_of(b));
    }
};

// Bodies that never move don't need testing against each other.
namespace layers {
constexpr JPH::ObjectLayer k_still = 0;
constexpr JPH::ObjectLayer k_moving = 1;
constexpr JPH::uint k_count = 2;
} // namespace layers

class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override {
        return layers::k_count;
    }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(layer));
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return static_cast<JPH::BroadPhaseLayer::Type>(layer) == layers::k_still ? "still"
                                                                                 : "moving";
    }
#endif
};

class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broad_phase) const override {
        return layer == layers::k_moving ||
               static_cast<JPH::BroadPhaseLayer::Type>(broad_phase) == layers::k_moving;
    }
};

class ObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a == layers::k_moving || b == layers::k_moving;
    }
};

// Leaves sensors out of queries.
class SolidBodies final : public JPH::BodyFilter {
public:
    bool ShouldCollideLocked(const JPH::Body& body) const override {
        return !body.IsSensor();
    }
};

// Leaves out sensors, and what a query's filter does.
class FilteredBodies final : public JPH::BodyFilter {
public:
    FilteredBodies(std::uint32_t layers, JPH::BodyID ignore) : m_layers(layers), m_ignore(ignore) {}

    bool ShouldCollide(const JPH::BodyID& body) const override {
        return body != m_ignore;
    }
    bool ShouldCollideLocked(const JPH::Body& body) const override {
        return !body.IsSensor() && (layers_of(body.GetCollisionGroup()).layers & m_layers) != 0;
    }

private:
    std::uint32_t m_layers;
    JPH::BodyID m_ignore;
};

// What a character bumps into, which isn't its own body.
class CharacterObstacles final : public JPH::BodyFilter {
public:
    CharacterObstacles(LayerBits layers, JPH::BodyID own) : m_layers(layers), m_own(own) {}

    bool ShouldCollide(const JPH::BodyID& body) const override {
        return body != m_own;
    }
    bool ShouldCollideLocked(const JPH::Body& body) const override {
        return !body.IsSensor() && layers_collide(m_layers, layers_of(body.GetCollisionGroup()));
    }

private:
    LayerBits m_layers;
    JPH::BodyID m_own;
};

// --- Conversions --------------------------------------------------------------------------------

JPH::Vec3 to_jolt(core::Vec3 v) {
    return JPH::Vec3(v.x, v.y, v.z);
}

JPH::Quat to_jolt(core::Quat q) {
    return JPH::Quat(q.x, q.y, q.z, q.w).Normalized();
}

core::Vec3 from_jolt(JPH::Vec3 v) {
    return core::Vec3{v.GetX(), v.GetY(), v.GetZ()};
}

core::Quat from_jolt(JPH::Quat q) {
    return core::Quat{q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
}

JPH::EMotionType to_jolt(MotionType motion) {
    switch (motion) {
    case MotionType::Static:
        return JPH::EMotionType::Static;
    case MotionType::Kinematic:
        return JPH::EMotionType::Kinematic;
    case MotionType::Dynamic:
        return JPH::EMotionType::Dynamic;
    }
    return JPH::EMotionType::Static;
}

std::uint64_t pack(BodyHandle handle) {
    return (std::uint64_t{handle.index} << 32) | handle.generation;
}

BodyHandle unpack(std::uint64_t value) {
    return BodyHandle{.index = static_cast<std::uint32_t>(value >> 32),
                      .generation = static_cast<std::uint32_t>(value)};
}

core::Result<JPH::RefConst<JPH::Shape>> make_shape(const Shape& shape) {
    JPH::Shape::ShapeResult result;
    if (const auto* box = std::get_if<BoxShape>(&shape)) {
        const core::Vec3 half = box->half_extents;
        // Rounded edges make collisions cheaper and steadier, but can't exceed half the box.
        const float rounding =
            std::min(JPH::cDefaultConvexRadius, 0.5f * std::min({half.x, half.y, half.z}));
        result = JPH::BoxShapeSettings(to_jolt(half), rounding).Create();
    } else if (const auto* sphere = std::get_if<SphereShape>(&shape)) {
        result = JPH::SphereShapeSettings(sphere->radius).Create();
    } else if (const auto* capsule = std::get_if<CapsuleShape>(&shape)) {
        result = capsule->half_height > 0.0f
                     ? JPH::CapsuleShapeSettings(capsule->half_height, capsule->radius).Create()
                     : JPH::SphereShapeSettings(capsule->radius).Create();
    } else if (const auto* convex = std::get_if<ConvexShape>(&shape)) {
        JPH::Array<JPH::Vec3> points;
        points.reserve(convex->points->size());
        for (const core::Vec3 point : *convex->points) {
            points.push_back(to_jolt(point));
        }
        // Jolt makes the rounding smaller by itself where the shape is thin.
        result = JPH::ConvexHullShapeSettings(points).Create();
    } else {
        const TriangleMesh& mesh = *std::get<MeshShape>(shape).mesh;
        JPH::VertexList vertices;
        vertices.reserve(mesh.vertices.size());
        for (const core::Vec3 vertex : mesh.vertices) {
            vertices.push_back(JPH::Float3(vertex.x, vertex.y, vertex.z));
        }
        JPH::IndexedTriangleList triangles;
        triangles.reserve(mesh.indices.size() / 3);
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            triangles.push_back(
                JPH::IndexedTriangle(mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]));
        }
        // It leaves out triangles without an area, and those that repeat.
        JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles));
        if (settings.mIndexedTriangles.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The mesh has no triangle with an area"};
        }
        result = settings.Create();
    }
    if (result.HasError()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::string("Jolt rejected the shape: ") + result.GetError().c_str()};
    }
    return JPH::RefConst<JPH::Shape>(result.Get());
}

// The convex and mesh shapes worked out ahead, by the points or the mesh each was made from.
class PreparedShapes {
public:
    void prepare(const Shape& shape) {
        const std::shared_ptr<const void> source = source_of(shape);
        if (source == nullptr || !detail::is_valid_shape(shape) || find(shape) != nullptr) {
            return;
        }
        const core::Result<JPH::RefConst<JPH::Shape>> made = make_shape(shape);
        if (!made.has_value()) {
            return;
        }
        const std::lock_guard lock(m_mutex);
        std::erase_if(m_shapes, [](const auto& entry) { return entry.second.source.expired(); });
        m_shapes.insert_or_assign(source.get(), Prepared{source, made.value()});
    }

    [[nodiscard]] JPH::RefConst<JPH::Shape> find(const Shape& shape) const {
        const std::shared_ptr<const void> source = source_of(shape);
        if (source == nullptr) {
            return nullptr;
        }
        const std::lock_guard lock(m_mutex);
        const auto found = m_shapes.find(source.get());
        // One that expired was another's, at the same address.
        return found == m_shapes.end() || found->second.source.expired() ? nullptr
                                                                         : found->second.shape;
    }

private:
    struct Prepared {
        std::weak_ptr<const void> source;
        JPH::RefConst<JPH::Shape> shape;
    };

    static std::shared_ptr<const void> source_of(const Shape& shape) {
        if (const auto* convex = std::get_if<ConvexShape>(&shape)) {
            return convex->points;
        }
        if (const auto* mesh = std::get_if<MeshShape>(&shape)) {
            return mesh->mesh;
        }
        return nullptr;
    }

    mutable std::mutex m_mutex;
    std::unordered_map<const void*, Prepared> m_shapes;
};

// A character's capsule, with its lowest point at the origin.
core::Result<JPH::RefConst<JPH::Shape>> make_character_shape(const CapsuleShape& capsule) {
    const core::Result<JPH::RefConst<JPH::Shape>> centered = make_shape(capsule);
    if (!centered.has_value()) {
        return centered.error();
    }
    return JPH::RefConst<JPH::Shape>(
        new JPH::RotatedTranslatedShape(JPH::Vec3(0.0f, capsule.half_height + capsule.radius, 0.0f),
                                        JPH::Quat::sIdentity(), centered.value()));
}

// Any unit vector at right angles to `axis`.
JPH::Vec3 perpendicular(JPH::Vec3 axis) {
    return axis.GetNormalizedPerpendicular();
}

// --- Contacts -----------------------------------------------------------------------------------

struct RawContact {
    ContactEvent::Kind kind;
    JPH::BodyID body_a;
    JPH::BodyID body_b;
    core::Vec3 point;
    core::Vec3 normal;
};

// Jolt reports contacts from its worker threads, so they are collected under a lock and turned into
// events once the step is over.
class ContactCollector final : public JPH::ContactListener {
public:
    void OnContactAdded(const JPH::Body& body_a, const JPH::Body& body_b,
                        const JPH::ContactManifold& manifold,
                        JPH::ContactSettings& /*settings*/) override {
        const JPH::Vec3 point = manifold.mRelativeContactPointsOn1.empty()
                                    ? JPH::Vec3(manifold.mBaseOffset)
                                    : JPH::Vec3(manifold.GetWorldSpaceContactPointOn1(0));
        const std::lock_guard lock(m_mutex);
        m_contacts.push_back(RawContact{ContactEvent::Kind::Began, body_a.GetID(), body_b.GetID(),
                                        from_jolt(point), from_jolt(manifold.mWorldSpaceNormal)});
    }

    void OnContactRemoved(const JPH::SubShapeIDPair& pair) override {
        const std::lock_guard lock(m_mutex);
        m_contacts.push_back(RawContact{ContactEvent::Kind::Ended, pair.GetBody1ID(),
                                        pair.GetBody2ID(), core::Vec3{}, core::Vec3{}});
    }

    // Called on the main thread, while no step is running. Swapped with `into`, which is cleared
    // first, so both lists keep their memory from step to step.
    void take(std::vector<RawContact>& into) {
        const std::lock_guard lock(m_mutex);
        into.clear();
        into.swap(m_contacts);
    }

private:
    std::mutex m_mutex;
    std::vector<RawContact> m_contacts;
};

// --- The world ----------------------------------------------------------------------------------

struct BodyRecord {
    JPH::BodyID id;
    MotionType motion = MotionType::Dynamic;
    // Whether it stands for a character, which alone moves and destroys it.
    bool is_character = false;
};

struct CharacterRecord {
    JPH::Ref<JPH::CharacterVirtual> character;
    BodyHandle body;
    LayerBits layers;
    float step_height = 0.0f;
    core::Vec3 velocity;
};

struct JointRecord {
    JPH::Ref<JPH::Constraint> constraint;
    BodyHandle body_a;
    BodyHandle body_b;
};

// What contacts need to know about a body, kept for one step after it is destroyed so contacts
// that end because of it can still be reported.
struct BodyIdentity {
    BodyHandle handle;
    std::uint64_t user_data = 0;
    // Jolt reports contacts with each triangle of a mesh, so those of a mesh's bodies are counted,
    // to report one contact for each pair of bodies.
    bool is_mesh = false;
};

struct Limits {
    JPH::uint max_bodies = 65536;
    JPH::uint max_body_pairs = 65536;
    JPH::uint max_contact_constraints = 16384;
    int threads = 0;
};

class JoltPhysics final : private JoltUser, public PhysicsWorld {
public:
    explicit JoltPhysics(const Limits& limits)
        : m_temp_allocator(16 * 1024 * 1024),
          m_job_system(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, limits.threads) {
        m_system.Init(limits.max_bodies, 0, limits.max_body_pairs, limits.max_contact_constraints,
                      m_broad_phase_layers, m_object_vs_broad_phase, m_object_pairs);
        m_system.SetContactListener(&m_contacts);
        m_system.SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));
    }

    ~JoltPhysics() override {
        JPH::BodyInterface& bodies = m_system.GetBodyInterface();
        // They take their bodies with them.
        m_characters.for_each([](core::Handle<CharacterRecord>, CharacterRecord& character) {
            character.character = nullptr;
        });
        m_joints.for_each([&](core::Handle<JointRecord>, JointRecord& joint) {
            m_system.RemoveConstraint(joint.constraint);
        });
        m_bodies.for_each([&](core::Handle<BodyRecord>, BodyRecord& body) {
            if (!body.is_character) {
                bodies.RemoveBody(body.id);
                bodies.DestroyBody(body.id);
            }
        });
    }

    JoltPhysics(const JoltPhysics&) = delete;
    JoltPhysics& operator=(const JoltPhysics&) = delete;

    void set_gravity(core::Vec3 gravity) override {
        m_system.SetGravity(to_jolt(gravity));
    }

    core::Vec3 gravity() const override {
        return from_jolt(m_system.GetGravity());
    }

    void prepare_shape(const Shape& shape) const override {
        m_prepared_shapes.prepare(shape);
    }

    core::Result<BodyHandle> create_body(const BodyDesc& desc) override {
        if (core::Result<void> valid = validate(desc); !valid.has_value()) {
            return valid.error();
        }
        const JPH::RefConst<JPH::Shape> ready = m_prepared_shapes.find(desc.shape);
        core::Result<JPH::RefConst<JPH::Shape>> shape =
            ready != nullptr ? core::Result<JPH::RefConst<JPH::Shape>>(ready)
                             : make_shape(desc.shape);
        if (!shape.has_value()) {
            return shape.error();
        }

        const bool moves = desc.motion != MotionType::Static;
        JPH::BodyCreationSettings settings(shape.value(), JPH::RVec3(to_jolt(desc.position)),
                                           to_jolt(desc.rotation), to_jolt(desc.motion),
                                           moves ? layers::k_moving : layers::k_still);
        settings.mFriction = desc.friction;
        settings.mRestitution = desc.restitution;
        settings.mLinearDamping = desc.linear_damping;
        settings.mAngularDamping = desc.angular_damping;
        settings.mGravityFactor = desc.gravity_scale;
        settings.mIsSensor = desc.is_sensor;
        settings.mMotionQuality = desc.continuous_collision ? JPH::EMotionQuality::LinearCast
                                                            : JPH::EMotionQuality::Discrete;
        if (moves) {
            settings.mLinearVelocity = to_jolt(desc.linear_velocity);
            settings.mAngularVelocity = to_jolt(desc.angular_velocity);
        }
        if (desc.motion == MotionType::Dynamic) {
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = desc.mass;
        }
        // A kinematic sensor still has to notice static bodies, such as a trigger on a moving door.
        settings.mCollideKinematicVsNonDynamic = desc.is_sensor;
        const bool is_mesh = std::holds_alternative<MeshShape>(desc.shape);
        // Lets bodies slide over the seams between a mesh's triangles without catching on them.
        settings.mEnhancedInternalEdgeRemoval = is_mesh;
        settings.mCollisionGroup = make_group(LayerBits{desc.layers, desc.collides_with});

        const core::Handle<BodyRecord> handle = m_bodies.create(BodyRecord{});
        settings.mUserData = pack(handle_cast<BodyTag>(handle));

        JPH::BodyInterface& bodies = m_system.GetBodyInterface();
        JPH::Body* const body = bodies.CreateBody(settings);
        if (body == nullptr) {
            m_bodies.destroy(handle);
            return core::Error{core::ErrorCode::OutOfMemory,
                               "The physics world has reached its body limit"};
        }
        bodies.AddBody(body->GetID(),
                       moves ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);

        BodyRecord& record = *m_bodies.get(handle);
        record.id = body->GetID();
        record.motion = desc.motion;
        m_identities[body->GetID().GetIndexAndSequenceNumber()] =
            BodyIdentity{handle_cast<BodyTag>(handle), desc.user_data, is_mesh};
        return handle_cast<BodyTag>(handle);
    }

    void destroy_body(BodyHandle body) override {
        const BodyRecord* const record = m_bodies.get(handle_cast<BodyRecord>(body));
        if (record == nullptr || record->is_character) {
            return;
        }
        m_joints.for_each([&](core::Handle<JointRecord> handle, JointRecord& joint) {
            if (joint.body_a == body || joint.body_b == body) {
                m_system.RemoveConstraint(joint.constraint);
                m_joints.destroy(handle);
            }
        });

        JPH::BodyInterface& bodies = m_system.GetBodyInterface();
        bodies.RemoveBody(record->id);
        bodies.DestroyBody(record->id);
        m_forgotten.push_back(record->id.GetIndexAndSequenceNumber());
        m_bodies.destroy(handle_cast<BodyRecord>(body));
    }

    std::optional<BodyState> body_state(BodyHandle body) const override {
        const BodyRecord* const record = m_bodies.get(handle_cast<BodyRecord>(body));
        if (record == nullptr) {
            return std::nullopt;
        }
        const JPH::BodyInterface& bodies = m_system.GetBodyInterface();
        JPH::RVec3 position;
        JPH::Quat rotation;
        bodies.GetPositionAndRotation(record->id, position, rotation);
        return BodyState{
            .position = from_jolt(JPH::Vec3(position)),
            .rotation = from_jolt(rotation),
            .linear_velocity = from_jolt(bodies.GetLinearVelocity(record->id)),
            .angular_velocity = from_jolt(bodies.GetAngularVelocity(record->id)),
            .is_awake = bodies.IsActive(record->id),
        };
    }

    void set_transform(BodyHandle body, core::Vec3 position, core::Quat rotation) override {
        if (const BodyRecord* const record = find(body);
            record != nullptr && !record->is_character) {
            m_system.GetBodyInterface().SetPositionAndRotation(
                record->id, JPH::RVec3(to_jolt(position)), to_jolt(rotation),
                record->motion == MotionType::Static ? JPH::EActivation::DontActivate
                                                     : JPH::EActivation::Activate);
        }
    }

    void move_kinematic(BodyHandle body, core::Vec3 position, core::Quat rotation,
                        float step_seconds) override {
        const BodyRecord* const record = find(body);
        if (record != nullptr && record->motion == MotionType::Kinematic && !record->is_character &&
            step_seconds > 0.0f) {
            m_system.GetBodyInterface().MoveKinematic(record->id, JPH::RVec3(to_jolt(position)),
                                                      to_jolt(rotation), step_seconds);
        }
    }

    void set_linear_velocity(BodyHandle body, core::Vec3 velocity) override {
        if (const BodyRecord* const record = find_moving(body)) {
            JPH::BodyInterface& bodies = m_system.GetBodyInterface();
            bodies.SetLinearVelocity(record->id, to_jolt(velocity));
            bodies.ActivateBody(record->id);
        }
    }

    void set_angular_velocity(BodyHandle body, core::Vec3 velocity) override {
        if (const BodyRecord* const record = find_moving(body)) {
            JPH::BodyInterface& bodies = m_system.GetBodyInterface();
            bodies.SetAngularVelocity(record->id, to_jolt(velocity));
            bodies.ActivateBody(record->id);
        }
    }

    void add_force(BodyHandle body, core::Vec3 force) override {
        if (const BodyRecord* const record = find_dynamic(body)) {
            m_system.GetBodyInterface().AddForce(record->id, to_jolt(force));
        }
    }

    void add_impulse(BodyHandle body, core::Vec3 impulse) override {
        if (const BodyRecord* const record = find_dynamic(body)) {
            m_system.GetBodyInterface().AddImpulse(record->id, to_jolt(impulse));
        }
    }

    core::Result<JointHandle> create_joint(const JointDesc& desc) override {
        const BodyRecord* const a = find(desc.body_a);
        const BodyRecord* const b = desc.body_b.is_valid() ? find(desc.body_b) : nullptr;
        if (a == nullptr || (desc.body_b.is_valid() && b == nullptr) || desc.body_a == desc.body_b) {
            return invalid("A joint needs two different bodies that exist");
        }

        core::Result<JPH::Ref<JPH::TwoBodyConstraintSettings>> settings = make_joint(desc.type);
        if (!settings.has_value()) {
            return settings.error();
        }

        // Jolt needs both bodies locked while it reads their starting positions. Jolt measures its
        // second body against its first, and the interface measures body_a against body_b, so body_b
        // goes first.
        const JPH::BodyID ids[] = {a->id, b != nullptr ? b->id : JPH::BodyID()};
        JPH::BodyLockMultiWrite lock(m_system.GetBodyLockInterface(), ids, b != nullptr ? 2 : 1);
        JPH::Body* const body_a = lock.GetBody(0);
        JPH::Body* const body_b = b != nullptr ? lock.GetBody(1) : &JPH::Body::sFixedToWorld;
        if (body_a == nullptr || body_b == nullptr) {
            return invalid("A joint's bodies could not be locked");
        }
        JPH::Ref<JPH::Constraint> constraint = settings.value()->Create(*body_b, *body_a);
        lock.ReleaseLocks();

        m_system.AddConstraint(constraint);
        m_system.GetBodyInterface().ActivateBody(a->id);
        if (b != nullptr) {
            m_system.GetBodyInterface().ActivateBody(b->id);
        }
        return handle_cast<JointTag>(
            m_joints.create(JointRecord{std::move(constraint), desc.body_a, desc.body_b}));
    }

    void destroy_joint(JointHandle joint) override {
        if (JointRecord* const record = m_joints.get(handle_cast<JointRecord>(joint))) {
            m_system.RemoveConstraint(record->constraint);
            m_joints.destroy(handle_cast<JointRecord>(joint));
        }
    }

    void step(float step_seconds) override {
        if (step_seconds <= 0.0f) {
            return;
        }
        // Collision steps keep fast bodies stable when the game's fixed step is long.
        const int collision_steps = std::max(1, static_cast<int>(std::ceil(step_seconds * 60.0f - 0.01f)));
        const JPH::EPhysicsUpdateError error =
            m_system.Update(step_seconds, collision_steps, &m_temp_allocator, &m_job_system);
        if (error != JPH::EPhysicsUpdateError::None) {
            DREAM_LOG_WARNING("Jolt: the step ran out of space for contacts or body pairs (error "
                              "{}); raise the limits under [physics3d.jolt]",
                              static_cast<unsigned>(error));
        }

        m_events.clear();
        m_contacts.take(m_taken_contacts);
        count_mesh_contacts();
        for (const RawContact& contact : m_taken_contacts) {
            const BodyIdentity* const a = identity(contact.body_a);
            const BodyIdentity* const b = identity(contact.body_b);
            if (a == nullptr || b == nullptr || ((a->is_mesh || b->is_mesh) && !reports(contact))) {
                continue;
            }
            m_events.push_back(ContactEvent{
                .kind = contact.kind,
                .body_a = a->handle,
                .body_b = b->handle,
                .user_data_a = a->user_data,
                .user_data_b = b->user_data,
                .point = contact.point,
                .normal = contact.normal,
            });
        }

        for (const std::uint32_t id : m_forgotten) {
            m_identities.erase(id);
        }
        m_forgotten.clear();
    }

    std::span<const ContactEvent> contact_events() const override {
        return m_events;
    }

    std::optional<RayHit> cast_ray(core::Vec3 origin, core::Vec3 direction,
                                   float max_distance) const override {
        return cast_ray_with(origin, direction, max_distance, SolidBodies{});
    }

    std::optional<RayHit> cast_ray_filtered(core::Vec3 origin, core::Vec3 direction,
                                            float max_distance,
                                            const QueryFilter& filter) const override {
        return cast_ray_with(origin, direction, max_distance,
                             FilteredBodies(filter.layers, id_of(filter.ignore)));
    }

    std::optional<RayHit> cast_shape(const Shape& shape, core::Vec3 position, core::Quat rotation,
                                     core::Vec3 direction, float max_distance,
                                     const QueryFilter& filter) const override {
        const float length = core::length(direction);
        if (!(length > 0.0f) || !(max_distance > 0.0f) || !detail::is_valid_shape(shape) ||
            std::holds_alternative<MeshShape>(shape)) {
            return std::nullopt;
        }
        const core::Result<JPH::RefConst<JPH::Shape>> moving = make_shape(shape);
        if (!moving.has_value()) {
            return std::nullopt;
        }

        const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(
            moving.value(), JPH::Vec3::sReplicate(1.0f),
            JPH::RMat44::sRotationTranslation(to_jolt(rotation), JPH::RVec3(to_jolt(position))),
            to_jolt(direction / length * max_distance));
        JPH::ShapeCastSettings settings;
        // A camera inside a wall's thickness must still find the wall.
        settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
        settings.mReturnDeepestPoint = true;
        const JPH::RVec3 base = cast.mCenterOfMassStart.GetTranslation();
        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
        m_system.GetNarrowPhaseQuery().CastShape(
            cast, settings, base, collector, {}, {},
            FilteredBodies(filter.layers, id_of(filter.ignore)));
        if (!collector.HadHit()) {
            return std::nullopt;
        }

        const JPH::ShapeCastResult& hit = collector.mHit;
        const BodyIdentity* const found = identity(hit.mBodyID2);
        return RayHit{
            .body = found != nullptr ? found->handle : BodyHandle{},
            .user_data = found != nullptr ? found->user_data : 0,
            .point = from_jolt(JPH::Vec3(base + hit.mContactPointOn2)),
            .normal = from_jolt(-hit.mPenetrationAxis.NormalizedOr(cast.mDirection.Normalized())),
            .distance = hit.mFraction * max_distance,
        };
    }

    Features features() const override {
        return Features{.level_shapes = true,
                        .layers = true,
                        .shape_casts = true,
                        .characters = true,
                        .swing_twist = true};
    }

    core::Result<CharacterHandle> create_character(const CharacterDesc& desc) override {
        if (core::Result<void> valid = validate(desc); !valid.has_value()) {
            return valid.error();
        }
        const core::Result<JPH::RefConst<JPH::Shape>> shape = make_character_shape(desc.shape);
        if (!shape.has_value()) {
            return shape.error();
        }

        JPH::CharacterVirtualSettings settings;
        settings.mShape = shape.value();
        settings.mInnerBodyShape = shape.value();
        settings.mInnerBodyLayer = layers::k_moving;
        settings.mMaxSlopeAngle = desc.max_slope_radians;
        settings.mMass = desc.mass;
        settings.mMaxStrength = desc.push_force;
        settings.mEnhancedInternalEdgeRemoval = true;
        // Only what touches the capsule's lower half holds it up.
        settings.mSupportingVolume =
            JPH::Plane(JPH::Vec3::sAxisY(), -(desc.shape.half_height + desc.shape.radius));

        const core::Handle<BodyRecord> body = m_bodies.create(BodyRecord{});
        JPH::Ref<JPH::CharacterVirtual> character = new JPH::CharacterVirtual(
            &settings, JPH::RVec3(to_jolt(desc.position)), JPH::Quat::sIdentity(),
            pack(handle_cast<BodyTag>(body)), &m_system);
        const JPH::BodyID id = character->GetInnerBodyID();
        if (id.IsInvalid()) {
            m_bodies.destroy(body);
            return core::Error{core::ErrorCode::OutOfMemory,
                               "The physics world has reached its body limit"};
        }
        const LayerBits layers{desc.layers, desc.collides_with};
        m_system.GetBodyInterface().SetCollisionGroup(id, make_group(layers));

        *m_bodies.get(body) = BodyRecord{id, MotionType::Kinematic, true};
        m_identities[id.GetIndexAndSequenceNumber()] =
            BodyIdentity{handle_cast<BodyTag>(body), desc.user_data, false};
        CharacterRecord record{std::move(character), handle_cast<BodyTag>(body), layers,
                               desc.step_height, core::Vec3{}};
        refresh(record);
        return handle_cast<CharacterTag>(m_characters.create(std::move(record)));
    }

    void destroy_character(CharacterHandle character) override {
        const CharacterRecord* const record = find(character);
        if (record == nullptr) {
            return;
        }
        m_forgotten.push_back(record->character->GetInnerBodyID().GetIndexAndSequenceNumber());
        m_bodies.destroy(handle_cast<BodyRecord>(record->body));
        m_characters.destroy(handle_cast<CharacterRecord>(character));
    }

    std::optional<CharacterState> character_state(CharacterHandle character) const override {
        const CharacterRecord* const record = find(character);
        if (record == nullptr) {
            return std::nullopt;
        }
        JPH::CharacterVirtual& walker = *record->character;
        CharacterState state{
            .position = from_jolt(JPH::Vec3(walker.GetPosition())),
            .velocity = record->velocity,
            .body = record->body,
        };
        switch (walker.GetGroundState()) {
        case JPH::CharacterBase::EGroundState::OnGround:
            state.ground = CharacterState::Ground::Standing;
            break;
        case JPH::CharacterBase::EGroundState::OnSteepGround:
            state.ground = CharacterState::Ground::Sliding;
            break;
        case JPH::CharacterBase::EGroundState::NotSupported:
        case JPH::CharacterBase::EGroundState::InAir:
            return state;
        }
        // The ground may have changed its speed since the last move, as a lift that starts does.
        walker.UpdateGroundVelocity();
        state.ground_normal = from_jolt(walker.GetGroundNormal());
        state.ground_velocity = from_jolt(walker.GetGroundVelocity());
        return state;
    }

    void move_character(CharacterHandle character, core::Vec3 velocity,
                        float step_seconds) override {
        CharacterRecord* const record = m_characters.get(handle_cast<CharacterRecord>(character));
        if (record == nullptr || !(step_seconds > 0.0f) || !detail::is_finite(velocity)) {
            return;
        }
        JPH::CharacterVirtual& walker = *record->character;
        JPH::CharacterVirtual::ExtendedUpdateSettings settings;
        settings.mWalkStairsStepUp = JPH::Vec3(0.0f, record->step_height, 0.0f);
        // A little more than a step, so it also stays on slopes that fall away.
        settings.mStickToFloorStepDown = JPH::Vec3(0.0f, -(record->step_height + 0.1f), 0.0f);

        const CharacterObstacles obstacles = obstacles_of(*record);
        const JPH::RVec3 before = walker.GetPosition();
        const bool stood = walker.IsSupported();
        const JPH::Vec3 wanted = to_jolt(velocity);
        walker.SetLinearVelocity(wanted);
        walker.ExtendedUpdate(step_seconds, m_system.GetGravity(), settings, {}, {}, obstacles, {},
                              m_temp_allocator);
        if (stood && walker.IsSupported() && record->step_height > 0.0f) {
            keep_pace(*record, wanted, JPH::Vec3(walker.GetPosition() - before), step_seconds);
        }
        record->velocity = from_jolt(JPH::Vec3(walker.GetPosition() - before) / step_seconds);
    }

    void set_character_position(CharacterHandle character, core::Vec3 position) override {
        CharacterRecord* const record = m_characters.get(handle_cast<CharacterRecord>(character));
        if (record != nullptr && detail::is_finite(position)) {
            record->character->SetPosition(JPH::RVec3(to_jolt(position)));
            record->velocity = core::Vec3{};
            refresh(*record);
        }
    }

    bool set_character_shape(CharacterHandle character, const CapsuleShape& shape) override {
        CharacterRecord* const record = m_characters.get(handle_cast<CharacterRecord>(character));
        if (record == nullptr || !detail::is_valid_shape(shape)) {
            return false;
        }
        const core::Result<JPH::RefConst<JPH::Shape>> made = make_character_shape(shape);
        // It may sink in by a hair where it already touches something.
        constexpr float k_allowed_depth = 0.01f;
        if (!made.has_value() ||
            !record->character->SetShape(made.value(), k_allowed_depth, {}, {},
                                         obstacles_of(*record), {}, m_temp_allocator)) {
            return false;
        }
        record->character->SetInnerBodyShape(made.value());
        return true;
    }

    void overlap(const Shape& shape, core::Vec3 position, core::Quat rotation,
                 std::vector<BodyHandle>& bodies) const override {
        bodies.clear();
        if (!detail::is_valid_shape(shape) || std::holds_alternative<MeshShape>(shape)) {
            return;
        }
        const core::Result<JPH::RefConst<JPH::Shape>> query = make_shape(shape);
        if (!query.has_value()) {
            return;
        }

        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
        m_system.GetNarrowPhaseQuery().CollideShape(
            query.value(), JPH::Vec3::sReplicate(1.0f),
            JPH::RMat44::sRotationTranslation(to_jolt(rotation), JPH::RVec3(to_jolt(position))),
            JPH::CollideShapeSettings(), JPH::RVec3::sZero(), collector);

        for (const JPH::CollideShapeResult& hit : collector.mHits) {
            if (const BodyIdentity* const found = identity(hit.mBodyID2)) {
                if (std::find(bodies.begin(), bodies.end(), found->handle) == bodies.end()) {
                    bodies.push_back(found->handle);
                }
            }
        }
    }

    std::size_t body_count() const override {
        return m_bodies.size();
    }

private:
    template <typename Filter>
    std::optional<RayHit> cast_ray_with(core::Vec3 origin, core::Vec3 direction, float max_distance,
                                        const Filter& bodies) const {
        const float length = core::length(direction);
        if (length <= 0.0f || !(max_distance > 0.0f)) {
            return std::nullopt;
        }
        const JPH::RRayCast ray{JPH::RVec3(to_jolt(origin)),
                                to_jolt(direction / length * max_distance)};
        JPH::RayCastResult hit;
        if (!m_system.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, bodies)) {
            return std::nullopt;
        }

        const JPH::RVec3 point = ray.GetPointOnRay(hit.mFraction);
        RayHit result{
            .point = from_jolt(JPH::Vec3(point)),
            .distance = hit.mFraction * max_distance,
        };
        const JPH::BodyLockRead lock(m_system.GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Body& body = lock.GetBody();
            result.normal = from_jolt(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point));
            result.body = unpack(body.GetUserData());
        }
        if (const BodyIdentity* const found = identity(hit.mBodyID)) {
            result.user_data = found->user_data;
        }
        return result;
    }

    JPH::CollisionGroup make_group(LayerBits bits) const {
        return bits.is_default()
                   ? JPH::CollisionGroup()
                   : JPH::CollisionGroup(m_layer_filter, bits.layers, bits.collides_with);
    }

    JPH::BodyID id_of(BodyHandle body) const {
        const BodyRecord* const record = find(body);
        return record != nullptr ? record->id : JPH::BodyID();
    }

    static CharacterObstacles obstacles_of(const CharacterRecord& record) {
        return CharacterObstacles(record.layers, record.character->GetInnerBodyID());
    }

    // Finds out what a character stands on, without moving it.
    void refresh(CharacterRecord& record) {
        record.character->RefreshContacts({}, {}, obstacles_of(record), {}, m_temp_allocator);
    }

    // How far a character's shape goes from its center at `from` before it meets something, as a
    // fraction of `by`, and how much what it meets faces up.
    struct Reach {
        float fraction = 1.0f;
        float up = 0.0f;
        bool hit = false;
    };

    Reach reach(const CharacterRecord& record, JPH::RVec3 from, JPH::Vec3 by) const {
        const JPH::RShapeCast cast(record.character->GetShape(), JPH::Vec3::sReplicate(1.0f),
                                   JPH::RMat44::sTranslation(from), by);
        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
        m_system.GetNarrowPhaseQuery().CastShape(cast, JPH::ShapeCastSettings(), from, collector,
                                                 {}, {}, obstacles_of(record));
        if (!collector.HadHit()) {
            return {};
        }
        const JPH::ShapeCastResult& hit = collector.mHit;
        Reach result{hit.mFraction, 0.0f, true};
        // At an edge, the way from the edge to the capsule; else the surface's own normal.
        result.up = -hit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sZero()).GetY();
        const JPH::BodyLockRead lock(m_system.GetBodyLockInterface(), hit.mBodyID2);
        if (lock.Succeeded()) {
            const JPH::Vec3 normal = lock.GetBody().GetWorldSpaceSurfaceNormal(
                hit.mSubShapeID2, from + hit.mContactPointOn2);
            result.up = std::max(result.up, normal.GetY());
        }
        return result;
    }

    // The capsule's round end takes the edge of a step for a slope, and climbs it slowly, which
    // shows as a stutter on stairs. So what the slope held it back by, it goes above the ground
    // instead: up, forward, and down again, if it can stand there. Jolt does the same by itself
    // where the edge is too steep to stand on. It keeps its pace up slopes too.
    void keep_pace(CharacterRecord& record, JPH::Vec3 wanted, JPH::Vec3 moved, float step_seconds) {
        JPH::CharacterVirtual& walker = *record.character;
        const JPH::Vec3 across(wanted.GetX(), 0.0f, wanted.GetZ());
        const float speed = across.Length();
        if (speed < 0.01f || walker.CanWalkStairs(wanted)) {
            return;
        }
        const JPH::Vec3 direction = across / speed;
        const float held_back = speed * step_seconds - std::max(moved.Dot(direction), 0.0f);
        if (held_back < 0.02f * speed * step_seconds) {
            return;
        }

        const JPH::RVec3 start = walker.GetCenterOfMassPosition();
        const JPH::Vec3 up(0.0f, record.step_height, 0.0f);
        const JPH::Vec3 lift = up * reach(record, start, up).fraction;
        // Not up to a ceiling or a wall itself, but as near as a character keeps to one.
        const float gap = walker.GetCharacterPadding();
        const JPH::Vec3 forward = direction * held_back;
        if (lift.GetY() <= gap || reach(record, start + lift, direction * (held_back + gap)).hit) {
            return;
        }
        const JPH::RVec3 above = start + lift + forward;
        const Reach floor = reach(record, above, -lift - up);
        const float steepest = walker.GetCosMaxSlopeAngle();
        if (!floor.hit) {
            return;
        }
        if (floor.up < steepest) {
            // On the edge itself: what lies past it must be something to stand on.
            constexpr float k_past_edge = 0.15f;
            const JPH::Vec3 further = direction * k_past_edge;
            const Reach past = reach(record, above + further, -lift - up);
            if (!past.hit || past.up < steepest || reach(record, above, further).hit) {
                return;
            }
        }
        const float down = (lift + up).GetY() * floor.fraction - gap / std::max(floor.up, 0.3f);
        const float rise = lift.GetY() - down;
        // A step down is for the next move, which stays on the ground by itself.
        if (rise < 0.0f) {
            return;
        }
        walker.SetPosition(walker.GetPosition() + forward + JPH::Vec3(0.0f, rise, 0.0f));
        refresh(record);
    }

    static std::uint64_t pair_key(const RawContact& contact) {
        const std::uint32_t a = contact.body_a.GetIndexAndSequenceNumber();
        const std::uint32_t b = contact.body_b.GetIndexAndSequenceNumber();
        return (std::uint64_t{std::min(a, b)} << 32) | std::max(a, b);
    }

    // How many triangles each body touches of each mesh's body, before and after a step.
    struct Touching {
        int before = 0;
        int now = 0;
        // Whether this step's began or ended is reported already.
        bool reported = false;
    };

    void count_mesh_contacts() {
        for (auto it = m_mesh_contacts.begin(); it != m_mesh_contacts.end();) {
            it->second.before = it->second.now;
            it->second.reported = false;
            it = it->second.now <= 0 ? m_mesh_contacts.erase(it) : std::next(it);
        }
        for (const RawContact& contact : m_taken_contacts) {
            const BodyIdentity* const a = identity(contact.body_a);
            const BodyIdentity* const b = identity(contact.body_b);
            if ((a != nullptr && a->is_mesh) || (b != nullptr && b->is_mesh)) {
                m_mesh_contacts[pair_key(contact)].now +=
                    contact.kind == ContactEvent::Kind::Began ? 1 : -1;
            }
        }
    }

    // Whether a contact with a mesh's triangle is the first of its bodies' or the last.
    bool reports(const RawContact& contact) {
        Touching& touching = m_mesh_contacts[pair_key(contact)];
        const bool began = contact.kind == ContactEvent::Kind::Began;
        const bool changes = began ? touching.before <= 0 && touching.now > 0
                                   : touching.before > 0 && touching.now <= 0;
        return changes && !std::exchange(touching.reported, true);
    }

    static core::Error invalid(const char* message) {
        return core::Error{core::ErrorCode::InvalidArgument, std::string(message)};
    }

    static core::Result<JPH::Ref<JPH::TwoBodyConstraintSettings>>
    make_joint(const JointType& type) {
        if (std::holds_alternative<FixedJoint>(type)) {
            auto settings = new JPH::FixedConstraintSettings();
            settings->mAutoDetectPoint = true;
            return JPH::Ref<JPH::TwoBodyConstraintSettings>(settings);
        }
        if (const auto* point = std::get_if<PointJoint>(&type)) {
            auto settings = new JPH::PointConstraintSettings();
            settings->mPoint1 = settings->mPoint2 = JPH::RVec3(to_jolt(point->anchor));
            return JPH::Ref<JPH::TwoBodyConstraintSettings>(settings);
        }
        if (const auto* hinge = std::get_if<HingeJoint>(&type)) {
            if (!(core::length(hinge->axis) > 0.0f)) {
                return invalid("A hinge needs an axis");
            }
            const float lowest = hinge->min_angle_radians.value_or(-core::k_pi);
            const float highest = hinge->max_angle_radians.value_or(core::k_pi);
            if (!(lowest <= 0.0f && highest >= 0.0f && lowest >= -core::k_pi &&
                  highest <= core::k_pi)) {
                return invalid("A hinge's limits must be within -pi and pi, around zero");
            }
            auto settings = new JPH::HingeConstraintSettings();
            const JPH::Vec3 axis = to_jolt(hinge->axis).Normalized();
            settings->mPoint1 = settings->mPoint2 = JPH::RVec3(to_jolt(hinge->anchor));
            settings->mHingeAxis1 = settings->mHingeAxis2 = axis;
            settings->mNormalAxis1 = settings->mNormalAxis2 = perpendicular(axis);
            settings->mLimitsMin = lowest;
            settings->mLimitsMax = highest;
            return JPH::Ref<JPH::TwoBodyConstraintSettings>(settings);
        }
        if (const auto* limb = std::get_if<SwingTwistJoint>(&type)) {
            if (!(limb->swing_radians >= 0.0f && limb->swing_radians <= core::k_pi &&
                  limb->min_twist_radians >= -core::k_pi && limb->min_twist_radians <= 0.0f &&
                  limb->max_twist_radians >= 0.0f && limb->max_twist_radians <= core::k_pi &&
                  limb->friction >= 0.0f)) {
                return invalid("A swing-twist joint's limits must be within pi, around zero");
            }
            auto settings = new JPH::SwingTwistConstraintSettings();
            const JPH::Quat a = to_jolt(limb->frame_a).Normalized();
            const JPH::Quat b = to_jolt(limb->frame_b).Normalized();
            // Jolt's first body is body_b, as in create_joint.
            settings->mPosition1 = settings->mPosition2 = JPH::RVec3(to_jolt(limb->anchor));
            settings->mTwistAxis1 = b.RotateAxisX();
            settings->mTwistAxis2 = a.RotateAxisX();
            settings->mPlaneAxis1 = b.RotateAxisY();
            settings->mPlaneAxis2 = a.RotateAxisY();
            settings->mNormalHalfConeAngle = limb->swing_radians;
            settings->mPlaneHalfConeAngle = limb->swing_radians;
            settings->mTwistMinAngle = limb->min_twist_radians;
            settings->mTwistMaxAngle = limb->max_twist_radians;
            settings->mMaxFrictionTorque = limb->friction;
            return JPH::Ref<JPH::TwoBodyConstraintSettings>(settings);
        }
        const auto& distance = std::get<DistanceJoint>(type);
        if (!(distance.min_distance >= 0.0f && distance.max_distance >= distance.min_distance)) {
            return invalid("A distance joint needs 0 <= min_distance <= max_distance");
        }
        auto settings = new JPH::DistanceConstraintSettings();
        settings->mPoint1 = JPH::RVec3(to_jolt(distance.anchor_b));
        settings->mPoint2 = JPH::RVec3(to_jolt(distance.anchor_a));
        settings->mMinDistance = distance.min_distance;
        settings->mMaxDistance = distance.max_distance;
        return JPH::Ref<JPH::TwoBodyConstraintSettings>(settings);
    }

    const BodyIdentity* identity(JPH::BodyID id) const {
        const auto found = m_identities.find(id.GetIndexAndSequenceNumber());
        return found == m_identities.end() ? nullptr : &found->second;
    }

    const BodyRecord* find(BodyHandle body) const {
        return m_bodies.get(handle_cast<BodyRecord>(body));
    }

    const CharacterRecord* find(CharacterHandle character) const {
        return m_characters.get(handle_cast<CharacterRecord>(character));
    }

    const BodyRecord* find_moving(BodyHandle body) const {
        const BodyRecord* const record = find(body);
        return record != nullptr && record->motion != MotionType::Static && !record->is_character
                   ? record
                   : nullptr;
    }

    const BodyRecord* find_dynamic(BodyHandle body) const {
        const BodyRecord* const record = find(body);
        return record != nullptr && record->motion == MotionType::Dynamic ? record : nullptr;
    }

    BroadPhaseLayers m_broad_phase_layers;
    ObjectVsBroadPhase m_object_vs_broad_phase;
    ObjectPairs m_object_pairs;
    JPH::Ref<LayerFilter> m_layer_filter = new LayerFilter();
    JPH::TempAllocatorImpl m_temp_allocator;
    JPH::JobSystemThreadPool m_job_system;
    mutable PreparedShapes m_prepared_shapes;
    ContactCollector m_contacts;
    std::vector<RawContact> m_taken_contacts;
    JPH::PhysicsSystem m_system;

    core::HandlePool<BodyRecord> m_bodies;
    core::HandlePool<JointRecord> m_joints;
    core::HandlePool<CharacterRecord> m_characters;
    std::unordered_map<std::uint64_t, Touching> m_mesh_contacts;
    std::unordered_map<std::uint32_t, BodyIdentity> m_identities;
    std::vector<std::uint32_t> m_forgotten;
    std::vector<ContactEvent> m_events;
};

core::Result<std::unique_ptr<PhysicsWorld>> create(const core::Config& config) {
    Limits limits;
    const auto read = [&](const char* key, JPH::uint& value) {
        if (const std::optional<std::int64_t> set = config.get_int(key); set.has_value()) {
            value = static_cast<JPH::uint>(std::clamp<std::int64_t>(*set, 16, 1 << 22));
        }
    };
    read("physics3d.jolt.max_bodies", limits.max_bodies);
    read("physics3d.jolt.max_body_pairs", limits.max_body_pairs);
    read("physics3d.jolt.max_contact_constraints", limits.max_contact_constraints);

    // Worker threads besides the caller's. The default leaves cores for rendering and the OS.
    const int cores = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    limits.threads = static_cast<int>(
        config.get_int("physics3d.jolt.threads").value_or(std::clamp(cores - 2, 1, 4)));
    limits.threads = std::clamp(limits.threads, 0, 64);

    return std::unique_ptr<PhysicsWorld>{std::make_unique<JoltPhysics>(limits)};
}

} // namespace

[[nodiscard]] core::Result<void> register_physics3d_jolt(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<PhysicsWorld>{.name = "jolt", .create = &create});
}

} // namespace dream::modules
