#include "dream/runtime/world.h"

#include "dream/core/profile.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dream::runtime {

namespace {

std::atomic<std::uint64_t> g_next_world_id{1};

// On an entity that is or was a parent: those that were given it as theirs, so destroying it needs
// no look at every other. Some may be gone or have another parent since, or be here twice.
struct Children {
    std::vector<Entity> entities;
    // How many there may be before those are cleared out.
    std::size_t most = 16;
};

bool is_child(const Registry& registry, Entity entity, Entity parent) {
    const Parent* const held = registry.valid(entity) ? registry.try_get<Parent>(entity) : nullptr;
    return held != nullptr && held->entity == parent;
}

// Called for every Parent that is added or replaced, through World::set_parent or not.
void note_child(Registry& registry, Entity child) {
    const Entity parent = registry.get<Parent>(child).entity;
    if (!registry.valid(parent)) {
        return;
    }
    Children& children = registry.get_or_emplace<Children>(parent);
    if (children.entities.size() >= children.most) {
        std::unordered_set<Entity> kept;
        std::erase_if(children.entities, [&](Entity entity) {
            return !is_child(registry, entity, parent) || !kept.insert(entity).second;
        });
        // Twice what is left, so clearing out stays rare however many there are.
        children.most = std::max<std::size_t>(16, children.entities.size() * 2);
    }
    children.entities.push_back(child);
}

core::Mat4 local_matrix(const Transform& transform) {
    return core::transform(transform.position, transform.rotation, transform.scale);
}

// Works out a parented entity's matrix, after its parent's. `done` avoids repeating shared parents.
// `done` holds, by entity index, the pass in which each entity was last resolved.
const core::Mat4& resolve(Registry& registry, Entity entity, std::vector<std::uint32_t>& done,
                          std::uint32_t pass) {
    WorldTransform& world = registry.get<WorldTransform>(entity);
    const auto index = static_cast<std::size_t>(entt::to_entity(entity));
    if (index >= done.size()) {
        done.resize(index + 1, 0);
    }
    if (done[index] == pass) {
        return world.matrix;
    }
    done[index] = pass;

    const core::Mat4 local = local_matrix(registry.get<Transform>(entity));
    const Parent* const parent = registry.try_get<Parent>(entity);
    if (parent != nullptr && registry.valid(parent->entity) &&
        registry.all_of<Transform, WorldTransform>(parent->entity)) {
        world.matrix = resolve(registry, parent->entity, done, pass) * local;
    } else {
        world.matrix = local;
    }
    return world.matrix;
}

} // namespace

World::World()
    : m_id(g_next_world_id.fetch_add(1, std::memory_order_relaxed)),
      m_lifetime(std::make_shared<const int>(0)) {
    m_registry.on_construct<Parent>().connect<&note_child>();
    m_registry.on_update<Parent>().connect<&note_child>();
}

Entity World::create_entity(std::string_view name) {
    const Entity entity = m_registry.create();
    m_registry.emplace<Transform>(entity);
    m_registry.emplace<WorldTransform>(entity);
    if (!name.empty()) {
        m_registry.emplace<Name>(entity, std::string(name));
    }
    return entity;
}

void World::destroy_entity(Entity entity) {
    if (!m_registry.valid(entity)) {
        return;
    }

    if (Children* const held = m_registry.try_get<Children>(entity)) {
        // Taken out first: a game's listener may add or destroy others meanwhile.
        const std::vector<Entity> children = std::move(held->entities);
        for (auto child = children.rbegin(); child != children.rend(); ++child) {
            if (is_child(m_registry, *child, entity)) {
                destroy_entity(*child);
            }
        }
    }
    if (m_registry.valid(entity)) {
        m_registry.destroy(entity);
    }
}

Entity World::find(std::string_view name) const {
    for (const auto [entity, entity_name] : m_registry.view<const Name>().each()) {
        if (entity_name.value == name) {
            return entity;
        }
    }
    return k_no_entity;
}

core::Result<void> World::set_parent(Entity child, Entity parent) {
    if (!m_registry.valid(child)) {
        return core::Error{core::ErrorCode::InvalidArgument, "The child entity doesn't exist"};
    }
    if (parent == k_no_entity) {
        m_registry.remove<Parent>(child);
        return {};
    }
    if (!m_registry.valid(parent)) {
        return core::Error{core::ErrorCode::InvalidArgument, "The parent entity doesn't exist"};
    }

    for (Entity ancestor = parent; ancestor != k_no_entity;) {
        if (ancestor == child) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "An entity can't be its own ancestor"};
        }
        const Parent* const next = m_registry.try_get<Parent>(ancestor);
        ancestor = next != nullptr ? next->entity : k_no_entity;
    }

    m_registry.emplace_or_replace<Parent>(child, parent);
    return {};
}

void World::update_transforms() {
    DREAM_PROFILE_ZONE("Update transforms");
    std::size_t updated = 0;
    const auto roots = m_registry.view<const Transform, WorldTransform>(entt::exclude<Parent>);
    for (const auto [entity, transform, world] : roots.each()) {
        world.matrix = local_matrix(transform);
        ++updated;
    }

    // A new pass number marks every entity unresolved without clearing anything, and the list
    // keeps its size, so updates allocate nothing once it has grown.
    if (++m_resolve_pass == 0) {
        std::ranges::fill(m_resolved, 0);
        m_resolve_pass = 1;
    }
    for (const auto entity : m_registry.view<Parent, Transform, WorldTransform>()) {
        resolve(m_registry, entity, m_resolved, m_resolve_pass);
        ++updated;
    }
    // Every entity with a Transform, which in practice is every entity.
    DREAM_PROFILE_VALUE("World transforms", updated);
}

} // namespace dream::runtime
