#include "dream/runtime/faces.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace dream::runtime {
namespace {

// A blink, in seconds.
constexpr float k_closing = 0.07f;
constexpr float k_closed = 0.03f;
constexpr float k_opening = 0.12f;
// A change smaller than this can't be seen.
constexpr float k_least = 1e-3f;

constexpr shape_keys::Layout k_layout{.stride = sizeof(ModelVertex),
                                      .position = offsetof(ModelVertex, position),
                                      .normal = offsetof(ModelVertex, normal),
                                      .tangent = offsetof(ModelVertex, tangent)};

core::Result<void> read_face(ComponentContext& context) {
    if (auto known = context.data.check_keys({"blink", "blink_every", "seconds", "shows"});
        !known.has_value()) {
        return known;
    }
    Face face;
    SettingReader read(context.data);
    if (context.data.has("blink")) {
        read.take([&] { return read.data().strings("blink"); }, face.blink);
    }
    read.number("blink_every", face.blink_every);
    read.number("seconds", face.seconds);
    if (!(face.blink_every > 0.0f) || !(face.seconds >= 0.0f)) {
        read.fail("'blink_every' must be over 0, and 'seconds' can't be negative");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    const ComponentData shows = context.data.child("shows");
    SettingReader read_shows(shows);
    for (const std::string& key : shows.keys()) {
        float weight = 0.0f;
        read_shows.number(key, weight);
        face.shows.insert_or_assign(key, weight);
    }
    if (auto done = read_shows.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Face>(context.entity, std::move(face));
    return {};
}

// From half as long to half as long again, as an entity's blinks should neither keep time nor come
// along with another's. The same each time that the game runs.
float until_blink(Entity entity, std::uint32_t blinks, float every) {
    std::uint32_t mixed = entt::to_integral(entity) * 0x9E3779B9U + blinks * 0x85EBCA6BU;
    mixed = (mixed ^ (mixed >> 15)) * 0x2C1B3C6DU;
    mixed = (mixed ^ (mixed >> 12)) * 0x297A2D39U;
    mixed ^= mixed >> 15;
    return every * (0.5f + static_cast<float>(mixed & 0xFFFFU) / 65535.0f);
}

// How far the eyes are closed, so long after a blink began.
float closed(float since) {
    if (since < 0.0f) {
        return 0.0f;
    }
    if (since < k_closing) {
        return since / k_closing;
    }
    return std::clamp(1.0f - (since - k_closing - k_closed) / k_opening, 0.0f, 1.0f);
}

} // namespace

Faces::Faces() = default;
Faces::~Faces() = default;

core::Result<void> Faces::initialize(App& app, Renderer& renderer) {
    auto module = app.create_module<shape_keys::ShapeKeys>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, renderer, std::move(module).value());
}

core::Result<void> Faces::initialize(App& app, Renderer& renderer,
                                     std::unique_ptr<shape_keys::ShapeKeys> module) {
    if (module == nullptr || app.device() == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Faces needs a shape_keys module and a graphics device"};
    }
    m_live.clear();
    m_device = app.device();
    m_module = std::move(module);
    renderer.set_faces(this);

    using core::FieldInfo;
    using core::FieldKind;
    app.scenes().register_component(
        "face", &read_face,
        {FieldInfo{.name = "blink_every",
                   .kind = FieldKind::Number,
                   .fallback = core::ConfigValue{4.0},
                   .help = "About so many seconds apart"},
         FieldInfo{.name = "seconds",
                   .kind = FieldKind::Number,
                   .fallback = core::ConfigValue{0.15},
                   .help = "How long what the game shows takes to come and go"}});
    return {};
}

std::vector<std::string_view> Faces::key_names(const ModelAsset& model) {
    std::vector<std::string_view> names;
    for (const ModelShapeKey& key : model.shapes.keys) {
        names.push_back(key.name);
    }
    return names;
}

void Faces::update(World& world, float seconds) {
    DREAM_PROFILE_ZONE("Faces");
    Registry& registry = world.registry();
    for (const auto [entity, face, mesh] : registry.view<Face, const MeshRenderer>().each()) {
        if (mesh.model == nullptr) {
            continue;
        }
        const std::vector<ModelShapeKey>& keys = mesh.model->shapes.keys;
        if (!face.warned) {
            const auto check = [&](const std::string& name) {
                if (std::ranges::find(keys, name, &ModelShapeKey::name) == keys.end()) {
                    DREAM_LOG_WARNING("Entity {}'s face shows '{}', a shape key that its model "
                                      "doesn't have",
                                      entt::to_integral(entity), name);
                    face.warned = true;
                }
            };
            std::ranges::for_each(face.blink, check);
            for (const auto& [name, weight] : face.shows) {
                check(name);
            }
        }

        float blink = 0.0f;
        if (!face.blink.empty()) {
            if (!face.started) {
                face.blink_in = until_blink(entity, face.blinks, face.blink_every);
            }
            face.blink_in -= seconds;
            blink = closed(-face.blink_in);
            if (-face.blink_in >= k_closing + k_closed + k_opening) {
                face.blink_in = until_blink(entity, ++face.blinks, face.blink_every);
            }
        }

        // At first it is all there at once.
        const float step =
            face.started && face.seconds > 0.0f ? std::max(seconds, 0.0f) / face.seconds : 1.0f;
        const auto toward = [step](float from, float to) {
            return from + std::clamp(to - from, -step, step);
        };
        const Animator* const animator = registry.try_get<Animator>(entity);
        face.weights.resize(keys.size());
        face.own.resize(keys.size());
        for (std::size_t index = 0; index < keys.size(); ++index) {
            const float played =
                animator != nullptr && animator->shape_weights.size() == keys.size()
                    ? animator->shape_weights[index]
                    : keys[index].weight;
            Face::Own& own = face.own[index];
            if (const auto shown = face.shows.find(keys[index].name); shown != face.shows.end()) {
                own.value = own.share > 0.0f ? toward(own.value, shown->second) : shown->second;
                own.share = toward(own.share, 1.0f);
            } else {
                own.share = toward(own.share, 0.0f);
            }
            float weight = played + (own.value - played) * own.share;
            if (blink > 0.0f &&
                std::ranges::find(face.blink, keys[index].name) != face.blink.end()) {
                weight = std::max(weight, blink);
            }
            face.weights[index] = weight;
        }
        face.started = true;
    }

    m_worlds.note(world);
    std::erase_if(m_live, [&](const auto& kept) {
        if (kept.first.first != world.id()) {
            return m_worlds.destroyed(kept.first.first);
        }
        const auto entity = static_cast<Entity>(kept.first.second);
        return !registry.valid(entity) || !registry.all_of<Face, MeshRenderer>(entity);
    });
    m_worlds.prune();
}

std::optional<Faces::Shaped> Faces::shaped(const World& world, Entity entity,
                                           const MeshRenderer& mesh, bool seen,
                                           rhi::CommandList& commands) {
    const Face* const face = world.registry().try_get<Face>(entity);
    if (face == nullptr || m_module == nullptr || mesh.model == nullptr) {
        return std::nullopt;
    }
    const ModelAsset& model = *mesh.model;
    const ModelShapes& shapes = model.shapes;
    if (shapes.keys.empty() || face->weights.size() != shapes.keys.size() ||
        !model.shape_indices.has_value() || std::ranges::all_of(face->weights, [](float weight) {
            return std::abs(weight) < k_least;
        })) {
        return std::nullopt;
    }

    const std::pair key{world.id(), static_cast<std::uint32_t>(entt::to_integral(entity))};
    auto found = m_live.find(key);
    if (found != m_live.end() &&
        (found->second.model != &model || found->second.version != mesh.model.version())) {
        m_live.erase(found);
        found = m_live.end();
    }
    const auto same = [](float one, float other) { return std::abs(one - other) < k_least; };
    if (found != m_live.end() &&
        (!seen || std::ranges::equal(found->second.weights, face->weights, same))) {
        return Shaped{.vertices = found->second.vertices->get()};
    }
    if (!seen) {
        return std::nullopt;
    }

    DREAM_PROFILE_ZONE("Shape keys");
    m_keys.clear();
    for (std::size_t index = 0; index < shapes.keys.size(); ++index) {
        m_keys.push_back({.moves = shapes.keys[index].moves, .weight = face->weights[index]});
    }
    const auto rest = std::as_bytes(std::span(shapes.vertices));
    m_shaped.resize(rest.size());
    if (!m_module->shape(k_layout, rest, m_keys, m_shaped)) {
        return std::nullopt;
    }
    if (found != m_live.end()) {
        // One that doesn't fit in this frame tries again in the next.
        const bool changed = commands.update_buffer(found->second.vertices->get(), m_shaped);
        if (changed) {
            found->second.weights = face->weights;
        }
        return Shaped{.vertices = found->second.vertices->get(), .changed = changed};
    }
    const auto made = m_device->create_buffer(rhi::BufferUsage::DynamicVertex, m_shaped);
    if (!made.has_value()) {
        DREAM_LOG_ERROR("A face's vertices can't be made: {}", made.error().message);
        return std::nullopt;
    }
    Live& live = m_live[key];
    live.model = &model;
    live.version = mesh.model.version();
    live.vertices.emplace(*m_device, made.value());
    live.weights = face->weights;
    return Shaped{.vertices = made.value(), .changed = true};
}

} // namespace dream::runtime
