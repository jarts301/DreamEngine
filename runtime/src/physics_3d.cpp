#include "dream/runtime/physics_3d.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/model.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/texture.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <variant>

namespace dream::runtime {
namespace {

using core::Quat;
using core::Vec3;
using core::Vec4;
using namespace physics3d;

std::uint64_t key_of(BodyHandle body) {
    return (std::uint64_t{body.index} << 32) | body.generation;
}

std::uint64_t to_user_data(Entity entity) {
    return static_cast<std::uint64_t>(entt::to_integral(entity));
}

Entity from_user_data(std::uint64_t value) {
    return static_cast<Entity>(static_cast<entt::id_type>(value));
}

core::Result<MotionType> read_motion(const ComponentData& data) {
    const core::Result<std::string> motion = data.text("motion", "dynamic");
    if (!motion.has_value()) {
        return motion.error();
    }
    if (motion.value() == "static") {
        return MotionType::Static;
    }
    if (motion.value() == "kinematic") {
        return MotionType::Kinematic;
    }
    if (motion.value() == "dynamic") {
        return MotionType::Dynamic;
    }
    return scene_error(std::format("unknown motion '{}'", motion.value()));
}

// A model's triangles, for convex and mesh shapes, without what only drawing needs.
struct ConvexModel {
    std::shared_ptr<const TriangleMesh> mesh;
};
struct MeshModel {
    std::shared_ptr<const TriangleMesh> mesh;
};

core::Result<std::shared_ptr<const TriangleMesh>> read_triangles(AssetPrepareContext& context) {
    const auto file = context.files.read(context.path);
    if (!file.has_value()) {
        return file.error();
    }
    // The parser reads the model's images too. Those in files of their own are read as the build
    // cooked them, which takes no decoding.
    const std::string_view path = context.path;
    const std::string folder(path.substr(0, path.rfind('/') + 1));
    const ModelFileReader read_image =
        [&](std::string_view relative) -> core::Result<std::vector<std::byte>> {
        const std::string image = folder + std::string(relative);
        auto cooked = context.files.read(cooked_texture_path(image));
        return cooked.has_value() ? std::move(cooked) : context.files.read(image);
    };
    const core::Result<ModelData> model = parse_glb(file.value(), read_image);
    if (!model.has_value()) {
        return model.error();
    }

    auto mesh = std::make_shared<TriangleMesh>();
    mesh->vertices.reserve(model.value().vertices.size());
    for (const ModelVertex& vertex : model.value().vertices) {
        mesh->vertices.push_back(vertex.position);
    }
    for (const ModelPart& part : model.value().parts) {
        // What a skeleton moves isn't where the file has it.
        if (part.skin >= 0) {
            continue;
        }
        const auto first = model.value().indices.begin() + part.first_index;
        mesh->indices.insert(mesh->indices.end(), first, first + part.index_count);
    }
    return std::shared_ptr<const TriangleMesh>(std::move(mesh));
}

Shape shape_of(const ConvexModel& model) {
    // Shares the mesh's vertices, and keeps the mesh alive for them.
    return ConvexShape{std::shared_ptr<const std::vector<Vec3>>(model.mesh, &model.mesh->vertices)};
}

Shape shape_of(const MeshModel& model) {
    return MeshShape{model.mesh};
}

// Reads the model and has the backend work its shape out, which takes long for a level's.
template <typename Model> AssetPreparer<Model> collision_loader(const PhysicsWorld& backend) {
    return [&backend](AssetPrepareContext& context) -> core::Result<AssetFinisher<Model>> {
        core::Result<std::shared_ptr<const TriangleMesh>> mesh = read_triangles(context);
        if (!mesh.has_value()) {
            return mesh.error();
        }
        const Model model{std::move(mesh).value()};
        backend.prepare_shape(shape_of(model));
        return AssetFinisher<Model>(
            [model](AssetLoadContext&) -> core::Result<std::optional<Model>> {
                return std::optional<Model>(model);
            });
    };
}

core::Result<Shape> read_model_shape(ComponentContext& context, bool convex) {
    const core::Result<std::string> path = context.data.text("model");
    if (!path.has_value()) {
        return path.error();
    }
    const auto shape = [](const auto& model) -> core::Result<Shape> {
        if (!model.has_value()) {
            return model.error();
        }
        return shape_of(*model.value());
    };
    return convex ? shape(context.assets.load<ConvexModel>(path.value()))
                  : shape(context.assets.load<MeshModel>(path.value()));
}

// A step from `from` toward `to`, of at most `most`.
Vec3 approach(Vec3 from, Vec3 to, float most) {
    const Vec3 way = to - from;
    const float length = core::length(way);
    return length <= most ? to : from + way * (most / length);
}

// The configuration's physics3d.layers, each a bit from the lowest up.
using LayerNames = std::vector<std::string>;

core::Result<std::uint32_t> layer_bits(const LayerNames& layers, const LayerNames& names) {
    std::uint32_t bits = 0;
    for (const std::string& name : names) {
        const auto found = std::find(layers.begin(), layers.end(), name);
        if (found == layers.end()) {
            return scene_error(
                std::format("no layer named '{}' in the setting 'physics3d.layers'", name));
        }
        bits |= std::uint32_t{1} << static_cast<std::uint32_t>(found - layers.begin());
    }
    return bits;
}

core::Result<void> read_layers(const ComponentData& data, const LayerNames& known,
                               std::uint32_t& layers, std::uint32_t& collides_with) {
    const auto read = [&](const char* key, std::uint32_t& into) -> core::Result<void> {
        if (!data.has(key)) {
            return {};
        }
        const core::Result<std::vector<std::string>> names = data.strings(key);
        if (!names.has_value()) {
            return names.error();
        }
        const core::Result<std::uint32_t> bits = layer_bits(known, names.value());
        if (!bits.has_value()) {
            return bits.error();
        }
        into = bits.value();
        return {};
    };
    if (core::Result<void> done = read("layers", layers); !done.has_value()) {
        return done;
    }
    return read("collides_with", collides_with);
}

core::Result<void> read_rigid_body(ComponentContext& context, const LayerNames& layers) {
    const ComponentData& data = context.data;
    if (core::Result<void> known = data.check_keys(
            {"motion", "shape", "half_extents", "radius", "half_height", "mass", "friction",
             "restitution", "linear_damping", "angular_damping", "gravity_scale", "velocity",
             "angular_velocity", "sensor", "continuous", "model", "layers", "collides_with"});
        !known.has_value()) {
        return known;
    }

    RigidBody3D body;
    const core::Result<MotionType> motion = read_motion(data);
    if (!motion.has_value()) {
        return motion.error();
    }
    body.desc.motion = motion.value();

    const core::Result<std::string> shape = data.text("shape", "box");
    if (!shape.has_value()) {
        return shape.error();
    }

    SettingReader read(data);
    if (shape.value() == "box") {
        BoxShape box;
        read.vec3("half_extents", box.half_extents);
        body.desc.shape = box;
    } else if (shape.value() == "sphere") {
        SphereShape sphere;
        read.number("radius", sphere.radius);
        body.desc.shape = sphere;
    } else if (shape.value() == "capsule") {
        CapsuleShape capsule;
        read.number("radius", capsule.radius);
        read.number("half_height", capsule.half_height);
        body.desc.shape = capsule;
    } else if (shape.value() == "convex" || shape.value() == "mesh") {
        core::Result<Shape> made = read_model_shape(context, shape.value() == "convex");
        if (!made.has_value()) {
            return made.error();
        }
        body.desc.shape = std::move(made).value();
    } else {
        return scene_error(std::format("unknown shape '{}'", shape.value()));
    }

    read.number("mass", body.desc.mass);
    read.number("friction", body.desc.friction);
    read.number("restitution", body.desc.restitution);
    read.number("linear_damping", body.desc.linear_damping);
    read.number("angular_damping", body.desc.angular_damping);
    read.number("gravity_scale", body.desc.gravity_scale);
    read.vec3("velocity", body.desc.linear_velocity);
    read.vec3("angular_velocity", body.desc.angular_velocity);
    read.flag("sensor", body.desc.is_sensor);
    read.flag("continuous", body.desc.continuous_collision);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    if (core::Result<void> done =
            read_layers(data, layers, body.desc.layers, body.desc.collides_with);
        !done.has_value()) {
        return done;
    }

    // Caught here, so the mistake is reported with the scene file's name.
    if (core::Result<void> valid = validate(body.desc); !valid.has_value()) {
        return valid;
    }
    context.world.registry().emplace_or_replace<RigidBody3D>(context.entity, body);
    return {};
}

core::Result<void> read_character(ComponentContext& context, const LayerNames& layers) {
    const ComponentData& data = context.data;
    if (core::Result<void> known = data.check_keys(
            {"radius", "height", "step_height", "max_slope", "mass", "push_force", "acceleration",
             "air_acceleration", "gravity_scale", "layers", "collides_with"});
        !known.has_value()) {
        return known;
    }

    Character3D character;
    CharacterDesc& desc = character.desc;
    float height = 1.8f;
    std::optional<float> max_slope;
    SettingReader read(data);
    read.number("radius", desc.shape.radius);
    read.number("height", height);
    read.number("step_height", desc.step_height);
    read.angle("max_slope", max_slope);
    read.number("mass", desc.mass);
    read.number("push_force", desc.push_force);
    read.number("acceleration", character.acceleration);
    read.number("air_acceleration", character.air_acceleration);
    read.number("gravity_scale", character.gravity_scale);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    if (core::Result<void> done = read_layers(data, layers, desc.layers, desc.collides_with);
        !done.has_value()) {
        return done;
    }
    if (height < 2.0f * desc.shape.radius) {
        return scene_error("a character's height can't be less than twice its radius");
    }
    desc.max_slope_radians = max_slope.value_or(desc.max_slope_radians);
    desc.shape.half_height = 0.5f * height - desc.shape.radius;
    if (!(character.acceleration >= 0.0f) || !(character.air_acceleration >= 0.0f)) {
        return scene_error("a character's acceleration can't be negative");
    }
    if (core::Result<void> valid = validate(desc); !valid.has_value()) {
        return valid;
    }
    context.world.registry().emplace_or_replace<Character3D>(context.entity, character);
    return {};
}

core::Result<void> read_joint(ComponentContext& context) {
    const ComponentData& data = context.data;
    if (core::Result<void> known = data.check_keys(
            {"type", "connected", "anchor", "axis", "min_angle", "max_angle", "connected_anchor",
             "min_distance", "max_distance"});
        !known.has_value()) {
        return known;
    }

    Joint3D joint;
    const core::Result<std::string> type = data.text("type", "point");
    if (!type.has_value()) {
        return type.error();
    }
    if (type.value() == "fixed") {
        joint.type = Joint3D::Type::Fixed;
    } else if (type.value() == "point") {
        joint.type = Joint3D::Type::Point;
    } else if (type.value() == "hinge") {
        joint.type = Joint3D::Type::Hinge;
    } else if (type.value() == "distance") {
        joint.type = Joint3D::Type::Distance;
    } else {
        return scene_error(std::format("unknown joint type '{}'", type.value()));
    }

    if (data.has("connected")) {
        const core::Result<std::string> name = data.text("connected");
        if (!name.has_value()) {
            return name.error();
        }
        joint.connected = context.find(name.value());
        if (joint.connected == k_no_entity) {
            return scene_error(std::format("no entity named '{}'", name.value()));
        }
    }

    SettingReader read(data);
    read.vec3("anchor", joint.anchor);
    read.vec3("axis", joint.axis);
    read.angle("min_angle", joint.min_angle_radians);
    read.angle("max_angle", joint.max_angle_radians);
    read.vec3("connected_anchor", joint.connected_anchor);
    read.number("min_distance", joint.min_distance);
    read.number("max_distance", joint.max_distance);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Joint3D>(context.entity, joint);
    return {};
}

Vec3 to_world(const Transform& transform, Vec3 local) {
    return transform.position + core::rotate(transform.rotation, local);
}

} // namespace

Physics3D::~Physics3D() {
    clear();
}

core::Result<void> Physics3D::initialize(App& app) {
    core::Result<std::unique_ptr<PhysicsWorld>> backend = app.create_module<PhysicsWorld>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app, std::move(backend).value());
}

core::Result<void> Physics3D::initialize(App& app, std::unique_ptr<PhysicsWorld> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Physics3D needs a backend"};
    }
    if (const auto gravity = app.config().get_float_list("physics3d.gravity");
        gravity.has_value()) {
        if (gravity->size() != 3) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'physics3d.gravity' must be a list of three numbers"};
        }
        backend->set_gravity(Vec3{static_cast<float>((*gravity)[0]),
                                  static_cast<float>((*gravity)[1]),
                                  static_cast<float>((*gravity)[2])});
    } else if (app.config().contains("physics3d.gravity")) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'physics3d.gravity' must be a list of three numbers"};
    }
    m_layers = {"default"};
    if (app.config().contains("physics3d.layers")) {
        const auto names = app.config().get_string_list("physics3d.layers");
        if (!names.has_value() || names->empty() || names->size() > 32) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'physics3d.layers' must be a list of 1 to 32 names"};
        }
        m_layers.assign(names->begin(), names->end());
    }

    clear();
    m_backend = std::move(backend);
    m_events = &app.events();
    app.assets().register_background_loader(collision_loader<ConvexModel>(*m_backend));
    app.assets().register_background_loader(collision_loader<MeshModel>(*m_backend));
    app.scenes().register_component("rigid_body", [layers = m_layers](ComponentContext& context) {
        return read_rigid_body(context, layers);
    });
    app.scenes().register_component("character", [layers = m_layers](ComponentContext& context) {
        return read_character(context, layers);
    });
    app.scenes().register_component("joint", &read_joint);
    return {};
}

void Physics3D::clear() {
    if (m_backend != nullptr) {
        for (const auto& [entity, joint] : m_joints) {
            m_backend->destroy_joint(joint.joint);
        }
        for (const auto& [entity, body] : m_bodies) {
            m_backend->destroy_body(body);
        }
        for (const auto& [entity, tracked] : m_characters) {
            m_backend->destroy_character(tracked.character);
        }
    }
    m_characters.clear();
    m_joints.clear();
    m_bodies.clear();
    m_entities.clear();
    m_contact_points.clear();
}

void Physics3D::attach(World* world) {
    clear();
    m_world = world;
}

BodyHandle Physics3D::body_of(Entity entity) const {
    const auto found = m_bodies.find(entity);
    return found == m_bodies.end() ? BodyHandle{} : found->second;
}

Entity Physics3D::entity_of(BodyHandle body) const {
    const auto found = m_entities.find(key_of(body));
    return found == m_entities.end() ? k_no_entity : found->second;
}

void Physics3D::remove_stale() {
    Registry& registry = m_world->registry();

    for (auto it = m_bodies.begin(); it != m_bodies.end();) {
        const RigidBody3D* const body =
            registry.valid(it->first) ? registry.try_get<RigidBody3D>(it->first) : nullptr;
        if (body == nullptr || body->body != it->second) {
            m_backend->destroy_body(it->second);
            m_entities.erase(key_of(it->second));
            if (registry.valid(it->first)) {
                registry.remove<PhysicsPose3D>(it->first);
            }
            it = m_bodies.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = m_characters.begin(); it != m_characters.end();) {
        const Character3D* const character =
            registry.valid(it->first) ? registry.try_get<Character3D>(it->first) : nullptr;
        if (character == nullptr || !character->enabled ||
            character->character != it->second.character) {
            m_backend->destroy_character(it->second.character);
            m_entities.erase(key_of(it->second.body));
            it = m_characters.erase(it);
        } else {
            ++it;
        }
    }

    // After the bodies, so a joint whose body was just rebuilt is rebuilt too.
    for (auto it = m_joints.begin(); it != m_joints.end();) {
        const Joint3D* const joint =
            registry.valid(it->first) ? registry.try_get<Joint3D>(it->first) : nullptr;
        const TrackedJoint& tracked = it->second;
        const bool bodies_changed =
            joint == nullptr || body_of(it->first) != tracked.body_a ||
            (joint->connected != k_no_entity && body_of(joint->connected) != tracked.body_b);
        if (joint == nullptr || joint->joint != tracked.joint || bodies_changed) {
            m_backend->destroy_joint(tracked.joint);
            it = m_joints.erase(it);
        } else {
            ++it;
        }
    }
}

void Physics3D::create_bodies() {
    Registry& registry = m_world->registry();
    for (const auto [entity, body, transform] :
         registry.view<RigidBody3D, const Transform>().each()) {
        if (body.failed || m_bodies.contains(entity)) {
            continue;
        }
        if (registry.all_of<Parent>(entity)) {
            DREAM_LOG_ERROR("Physics3D: entity {} has a parent, so it can't have a rigid body",
                            entt::to_integral(entity));
            body.failed = true;
            continue;
        }

        BodyDesc desc = body.desc;
        desc.position = transform.position;
        desc.rotation = transform.rotation;
        desc.user_data = to_user_data(entity);
        const core::Result<BodyHandle> created = m_backend->create_body(desc);
        if (!created.has_value()) {
            DREAM_LOG_ERROR("Physics3D: entity {}'s body: {}", entt::to_integral(entity),
                            created.error().message);
            body.failed = true;
            continue;
        }

        body.body = created.value();
        m_bodies.emplace(entity, created.value());
        m_entities.emplace(key_of(created.value()), entity);
        if (desc.motion == MotionType::Dynamic) {
            registry.emplace_or_replace<PhysicsPose3D>(entity, transform.position,
                                                       transform.rotation, transform.position,
                                                       transform.rotation);
        }
    }
}

void Physics3D::create_characters() {
    Registry& registry = m_world->registry();
    for (const auto [entity, character, transform] :
         registry.view<Character3D, const Transform>().each()) {
        if (!character.enabled) {
            character.character = {};
            character.velocity = {};
            character.jump = 0.0f;
            continue;
        }
        if (character.failed || m_characters.contains(entity)) {
            continue;
        }
        if (registry.any_of<Parent, RigidBody3D>(entity)) {
            DREAM_LOG_ERROR("Physics3D: entity {} has a parent or a rigid body, so it can't have a "
                            "character",
                            entt::to_integral(entity));
            character.failed = true;
            continue;
        }

        CharacterDesc desc = character.desc;
        desc.position = transform.position;
        desc.user_data = to_user_data(entity);
        const core::Result<CharacterHandle> created = m_backend->create_character(desc);
        const std::optional<CharacterState> state =
            created.has_value() ? m_backend->character_state(created.value()) : std::nullopt;
        if (!state.has_value()) {
            DREAM_LOG_ERROR("Physics3D: entity {}'s character: {}", entt::to_integral(entity),
                            created.has_value() ? "it is gone" : created.error().message);
            character.failed = true;
            continue;
        }

        character.character = created.value();
        character.ground = state->ground;
        character.ground_normal = state->ground_normal;
        m_characters.emplace(entity, TrackedCharacter{.character = created.value(),
                                                      .body = state->body,
                                                      .velocity = character.velocity,
                                                      .previous_position = transform.position,
                                                      .position = transform.position});
        m_entities.emplace(key_of(state->body), entity);
    }
}

void Physics3D::move_characters(float step_seconds) {
    if (m_characters.empty()) {
        return;
    }
    DREAM_PROFILE_ZONE("Physics 3D characters");
    const Vec3 gravity = m_backend->gravity();
    // In the registry's order, not the map's, so that every run moves them in the same one.
    for (const auto [entity, character] : m_world->registry().view<Character3D>().each()) {
        const auto found = m_characters.find(entity);
        if (found == m_characters.end()) {
            continue;
        }
        TrackedCharacter& tracked = found->second;
        const std::optional<CharacterState> before = m_backend->character_state(tracked.character);
        if (!before.has_value()) {
            continue;
        }

        const bool stands = before->ground == CharacterState::Ground::Standing;
        const Vec3 ground = stands ? before->ground_velocity : Vec3{};
        const Vec3 across =
            approach(Vec3{tracked.velocity.x, 0.0f, tracked.velocity.z},
                     Vec3{character.walk.x + ground.x, 0.0f, character.walk.z + ground.z},
                     (stands ? character.acceleration : character.air_acceleration) * step_seconds);
        float up = tracked.velocity.y;
        if (stands) {
            up = ground.y + std::max(character.jump, 0.0f);
        } else {
            up += gravity.y * character.gravity_scale * step_seconds;
        }
        character.jump = 0.0f;
        const Vec3 velocity{across.x, up, across.z};
        m_backend->move_character(tracked.character, velocity, step_seconds);

        tracked.velocity = velocity;
        tracked.previous_position = tracked.position;
        if (const std::optional<CharacterState> after =
                m_backend->character_state(tracked.character)) {
            tracked.position = after->position;
            character.velocity = after->velocity;
            character.ground = after->ground;
            character.ground_normal = after->ground_normal;
            // A ceiling ends a jump, and what holds it up without being ground, such as a gap
            // between two steep slopes, ends a fall. It would fall faster and faster in its place.
            if (std::abs(after->velocity.y) < 0.5f * std::abs(up) || after->velocity.y * up < 0.0f) {
                tracked.velocity.y = after->velocity.y * up > 0.0f ? after->velocity.y : 0.0f;
            }
        }
    }
}

void Physics3D::create_joints() {
    Registry& registry = m_world->registry();
    for (const auto [entity, joint] : registry.view<Joint3D>().each()) {
        if (joint.failed || m_joints.contains(entity)) {
            continue;
        }
        const BodyHandle body_a = body_of(entity);
        const BodyHandle body_b =
            joint.connected == k_no_entity ? BodyHandle{} : body_of(joint.connected);
        const bool connected_missing =
            joint.connected != k_no_entity &&
            (!registry.valid(joint.connected) || !registry.all_of<RigidBody3D>(joint.connected));
        if (!registry.all_of<RigidBody3D>(entity) || connected_missing) {
            DREAM_LOG_ERROR("Physics3D: entity {}'s joint needs a rigid body on both ends",
                            entt::to_integral(entity));
            joint.failed = true;
            continue;
        }
        // A body that failed is reported already; one not yet created waits for the next step.
        if (!body_a.is_valid() || (joint.connected != k_no_entity && !body_b.is_valid())) {
            const bool gave_up =
                registry.get<RigidBody3D>(entity).failed ||
                (joint.connected != k_no_entity && registry.get<RigidBody3D>(joint.connected).failed);
            joint.failed = gave_up;
            continue;
        }

        const Transform& own = registry.get<Transform>(entity);
        const Vec3 anchor = to_world(own, joint.anchor);
        JointType type;
        switch (joint.type) {
        case Joint3D::Type::Fixed:
            type = FixedJoint{};
            break;
        case Joint3D::Type::Point:
            type = PointJoint{anchor};
            break;
        case Joint3D::Type::Hinge:
            type = HingeJoint{anchor, core::rotate(own.rotation, joint.axis),
                              joint.min_angle_radians, joint.max_angle_radians};
            break;
        case Joint3D::Type::Distance: {
            const Vec3 other = joint.connected == k_no_entity
                                   ? joint.connected_anchor
                                   : to_world(registry.get<Transform>(joint.connected),
                                              joint.connected_anchor);
            type = DistanceJoint{anchor, other, joint.min_distance, joint.max_distance};
            break;
        }
        }

        const core::Result<JointHandle> created =
            m_backend->create_joint(JointDesc{body_a, body_b, type});
        if (!created.has_value()) {
            DREAM_LOG_ERROR("Physics3D: entity {}'s joint: {}", entt::to_integral(entity),
                            created.error().message);
            joint.failed = true;
            continue;
        }
        joint.joint = created.value();
        m_joints.emplace(entity, TrackedJoint{created.value(), body_a, body_b});
    }
}

void Physics3D::step(float step_seconds) {
    if (m_backend == nullptr || m_world == nullptr || !(step_seconds > 0.0f)) {
        return;
    }
    DREAM_PROFILE_ZONE("Physics 3D step");
    remove_stale();
    create_bodies();
    create_joints();
    create_characters();

    Registry& registry = m_world->registry();
    for (const auto [entity, body, transform] :
         registry.view<const RigidBody3D, const Transform>().each()) {
        if (body.desc.motion == MotionType::Kinematic && m_bodies.contains(entity)) {
            m_backend->move_kinematic(body.body, transform.position, transform.rotation,
                                      step_seconds);
        }
    }

    // After the kinematic bodies have their speeds, so characters ride them, and before the rest
    // moves, so it meets them where they are.
    move_characters(step_seconds);

    {
        DREAM_PROFILE_ZONE("Physics 3D simulate");
        m_backend->step(step_seconds);
    }
    DREAM_PROFILE_VALUE("Physics 3D bodies", m_bodies.size());
    DREAM_PROFILE_VALUE("Physics 3D contact events", m_backend->contact_events().size());

    for (const auto [entity, body, pose] : registry.view<const RigidBody3D, PhysicsPose3D>().each()) {
        if (const std::optional<BodyState> state = m_backend->body_state(body.body)) {
            pose.previous_position = pose.position;
            pose.previous_rotation = pose.rotation;
            pose.position = state->position;
            pose.rotation = state->rotation;
        }
    }

    // Copied first, because a listener may add or remove bodies.
    const std::span<const ContactEvent> raw = m_backend->contact_events();
    std::vector<Contact3D>& contacts = m_contacts;
    contacts.clear();
    m_contact_points.clear();
    for (const ContactEvent& event : raw) {
        contacts.push_back(Contact3D{
            .kind = event.kind,
            .a = from_user_data(event.user_data_a),
            .b = from_user_data(event.user_data_b),
            .point = event.point,
            .normal = event.normal,
        });
        if (event.kind == ContactEvent::Kind::Began) {
            m_contact_points.push_back(event.point);
        }
    }
    if (m_events != nullptr) {
        m_events->publish(PhysicsStepped3D{this, step_seconds});
        for (const Contact3D& contact : contacts) {
            m_events->publish(contact);
        }
    }
}

void Physics3D::claim(BodyHandle body, Entity entity) {
    m_entities.insert_or_assign(key_of(body), entity);
}

void Physics3D::disclaim(BodyHandle body) {
    m_entities.erase(key_of(body));
}

void Physics3D::update_transforms(float alpha) {
    m_alpha = std::clamp(alpha, 0.0f, 1.0f);
    if (m_world == nullptr) {
        return;
    }
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    for (const auto [entity, pose, transform] :
         m_world->registry().view<const PhysicsPose3D, Transform>().each()) {
        transform.position = core::lerp(pose.previous_position, pose.position, t);
        transform.rotation = core::slerp(pose.previous_rotation, pose.rotation, t);
    }
    for (const auto& [entity, tracked] : m_characters) {
        if (!m_world->registry().valid(entity)) {
            continue;
        }
        // One that is off is moved by others from now on.
        const Character3D* const character = m_world->registry().try_get<Character3D>(entity);
        Transform* const transform = m_world->registry().try_get<Transform>(entity);
        if (transform != nullptr && (character == nullptr || character->enabled)) {
            transform->position = core::lerp(tracked.previous_position, tracked.position, t);
        }
    }
}

void Physics3D::debug_draw(DebugLines& lines) const {
    if (m_backend == nullptr || m_world == nullptr) {
        return;
    }
    constexpr Vec4 k_static{0.55f, 0.55f, 0.55f, 1.0f};
    constexpr Vec4 k_kinematic{0.25f, 0.55f, 1.0f, 1.0f};
    constexpr Vec4 k_awake{0.2f, 1.0f, 0.3f, 1.0f};
    constexpr Vec4 k_asleep{0.1f, 0.45f, 0.15f, 1.0f};
    constexpr Vec4 k_sensor{1.0f, 0.85f, 0.1f, 1.0f};
    constexpr Vec4 k_contact{1.0f, 0.2f, 0.2f, 1.0f};
    constexpr Vec4 k_joint{1.0f, 0.4f, 1.0f, 1.0f};

    const Registry& registry = m_world->registry();
    for (const auto& [entity, handle] : m_bodies) {
        const std::optional<BodyState> state = m_backend->body_state(handle);
        const RigidBody3D* const body = registry.try_get<RigidBody3D>(entity);
        if (!state.has_value() || body == nullptr) {
            continue;
        }
        const BodyDesc& desc = body->desc;
        Vec4 color = k_awake;
        if (desc.is_sensor) {
            color = k_sensor;
        } else if (desc.motion == MotionType::Static) {
            color = k_static;
        } else if (desc.motion == MotionType::Kinematic) {
            color = k_kinematic;
        } else if (!state->is_awake) {
            color = k_asleep;
        }

        if (const auto* box = std::get_if<BoxShape>(&desc.shape)) {
            lines.box(state->position, state->rotation, box->half_extents, color);
        } else if (const auto* sphere = std::get_if<SphereShape>(&desc.shape)) {
            lines.sphere(state->position, state->rotation, sphere->radius, color);
        } else if (const auto* capsule = std::get_if<CapsuleShape>(&desc.shape)) {
            lines.capsule(state->position, state->rotation, capsule->half_height, capsule->radius,
                          color);
        } else if (const auto* mesh = std::get_if<MeshShape>(&desc.shape)) {
            const auto corner = [&](std::size_t index) {
                return state->position +
                       core::rotate(state->rotation,
                                    mesh->mesh->vertices[mesh->mesh->indices[index]]);
            };
            // A level can have more triangles than lines are any use for.
            constexpr std::size_t k_most_indices = 3 * 20000;
            const std::size_t count = std::min(mesh->mesh->indices.size(), k_most_indices);
            for (std::size_t i = 0; i + 2 < count; i += 3) {
                lines.line(corner(i), corner(i + 1), color);
                lines.line(corner(i + 1), corner(i + 2), color);
                lines.line(corner(i + 2), corner(i), color);
            }
        } else {
            // The box around it: its faces are the backend's to know.
            const auto& points = *std::get<ConvexShape>(desc.shape).points;
            Vec3 lowest = points.front();
            Vec3 highest = points.front();
            for (const Vec3 point : points) {
                lowest = Vec3{std::min(lowest.x, point.x), std::min(lowest.y, point.y),
                              std::min(lowest.z, point.z)};
                highest = Vec3{std::max(highest.x, point.x), std::max(highest.y, point.y),
                               std::max(highest.z, point.z)};
            }
            lines.box(state->position + core::rotate(state->rotation, (lowest + highest) * 0.5f),
                      state->rotation, (highest - lowest) * 0.5f, color);
        }
    }

    constexpr Vec4 k_character{0.3f, 0.9f, 1.0f, 1.0f};
    for (const auto& [entity, tracked] : m_characters) {
        const Character3D* const character = registry.try_get<Character3D>(entity);
        if (character == nullptr) {
            continue;
        }
        const CapsuleShape& shape = character->desc.shape;
        lines.capsule(tracked.position + Vec3{0.0f, shape.half_height + shape.radius, 0.0f}, Quat{},
                      shape.half_height, shape.radius, k_character);
    }

    // A line from each jointed body to its anchor's current place.
    for (const auto& [entity, tracked] : m_joints) {
        const Joint3D* const joint = registry.try_get<Joint3D>(entity);
        const std::optional<BodyState> state = m_backend->body_state(body_of(entity));
        if (joint == nullptr || !state.has_value()) {
            continue;
        }
        const Vec3 anchor = state->position + core::rotate(state->rotation, joint->anchor);
        lines.line(state->position, anchor, k_joint);
        lines.cross(anchor, 0.1f, k_joint);
    }

    for (const Vec3& point : m_contact_points) {
        lines.cross(point, 0.15f, k_contact);
    }
}

std::optional<BodyState> Physics3D::body_state(Entity entity) const {
    const BodyHandle body = body_of(entity);
    return m_backend != nullptr && body.is_valid() ? m_backend->body_state(body) : std::nullopt;
}

void Physics3D::add_force(Entity entity, Vec3 force) {
    if (const BodyHandle body = body_of(entity); body.is_valid()) {
        m_backend->add_force(body, force);
    }
}

void Physics3D::add_impulse(Entity entity, Vec3 impulse) {
    if (const BodyHandle body = body_of(entity); body.is_valid()) {
        m_backend->add_impulse(body, impulse);
    }
}

void Physics3D::set_linear_velocity(Entity entity, Vec3 velocity) {
    if (const BodyHandle body = body_of(entity); body.is_valid()) {
        m_backend->set_linear_velocity(body, velocity);
    }
}

void Physics3D::set_angular_velocity(Entity entity, Vec3 velocity) {
    if (const BodyHandle body = body_of(entity); body.is_valid()) {
        m_backend->set_angular_velocity(body, velocity);
    }
}

void Physics3D::teleport(Entity entity, Vec3 position, Quat rotation) {
    if (m_world == nullptr || !m_world->registry().valid(entity)) {
        return;
    }
    Registry& registry = m_world->registry();
    if (Transform* const transform = registry.try_get<Transform>(entity)) {
        transform->position = position;
        transform->rotation = rotation;
    }
    if (PhysicsPose3D* const pose = registry.try_get<PhysicsPose3D>(entity)) {
        *pose = PhysicsPose3D{position, rotation, position, rotation};
    }
    if (const auto found = m_characters.find(entity); found != m_characters.end()) {
        TrackedCharacter& tracked = found->second;
        tracked.velocity = Vec3{};
        tracked.previous_position = tracked.position = position;
        m_backend->set_character_position(tracked.character, position);
    }
    if (const BodyHandle body = body_of(entity); body.is_valid()) {
        m_backend->set_transform(body, position, rotation);
    }
}

std::optional<RayHit3D> Physics3D::cast_ray(Vec3 origin, Vec3 direction, float max_distance) const {
    if (m_backend == nullptr) {
        return std::nullopt;
    }
    const std::optional<RayHit> hit = m_backend->cast_ray(origin, direction, max_distance);
    if (!hit.has_value()) {
        return std::nullopt;
    }
    return RayHit3D{entity_of(hit->body), hit->point, hit->normal, hit->distance};
}

std::optional<RayHit3D> Physics3D::cast_ray(Vec3 origin, Vec3 direction, float max_distance,
                                            const QueryFilter3D& filter) const {
    if (m_backend == nullptr) {
        return std::nullopt;
    }
    const std::optional<RayHit> hit = m_backend->cast_ray_filtered(
        origin, direction, max_distance, QueryFilter{filter.layers, body_to_ignore(filter.ignore)});
    if (!hit.has_value()) {
        return std::nullopt;
    }
    return RayHit3D{entity_of(hit->body), hit->point, hit->normal, hit->distance};
}

std::optional<RayHit3D> Physics3D::cast_shape(const Shape& shape, Vec3 position, Quat rotation,
                                              Vec3 direction, float max_distance,
                                              const QueryFilter3D& filter) const {
    if (m_backend == nullptr) {
        return std::nullopt;
    }
    const std::optional<RayHit> hit =
        m_backend->cast_shape(shape, position, rotation, direction, max_distance,
                              QueryFilter{filter.layers, body_to_ignore(filter.ignore)});
    if (!hit.has_value()) {
        return std::nullopt;
    }
    return RayHit3D{entity_of(hit->body), hit->point, hit->normal, hit->distance};
}

BodyHandle Physics3D::body_to_ignore(Entity entity) const {
    const auto character = m_characters.find(entity);
    return character != m_characters.end() ? character->second.body : body_of(entity);
}

bool Physics3D::resize_character(Entity entity, float radius, float height) {
    const auto found = m_characters.find(entity);
    if (found == m_characters.end() || !(height >= 2.0f * radius)) {
        return false;
    }
    const CapsuleShape shape{.half_height = 0.5f * height - radius, .radius = radius};
    if (!m_backend->set_character_shape(found->second.character, shape)) {
        return false;
    }
    if (Character3D* const character = m_world->registry().try_get<Character3D>(entity)) {
        character->desc.shape = shape;
    }
    return true;
}

Features Physics3D::features() const {
    return m_backend != nullptr ? m_backend->features() : Features{};
}

core::Result<std::uint32_t> Physics3D::layers(std::initializer_list<std::string_view> names) const {
    return layer_bits(m_layers, LayerNames(names.begin(), names.end()));
}

void Physics3D::overlap(const Shape& shape, Vec3 position, Quat rotation,
                        std::vector<Entity>& entities) const {
    entities.clear();
    if (m_backend == nullptr) {
        return;
    }
    std::vector<BodyHandle> bodies;
    m_backend->overlap(shape, position, rotation, bodies);
    for (const BodyHandle body : bodies) {
        if (const Entity entity = entity_of(body); entity != k_no_entity) {
            entities.push_back(entity);
        }
    }
}

void Physics3D::set_gravity(Vec3 gravity) {
    if (m_backend != nullptr) {
        m_backend->set_gravity(gravity);
    }
}

} // namespace dream::runtime
