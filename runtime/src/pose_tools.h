#pragma once

#include "dream/core/math/matrix.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/model.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

// For what changes a pose between its clips and the picture: InverseKinematics and Ragdolls.
namespace dream::runtime {

[[nodiscard]] inline std::int32_t joint_named(const ModelSkeleton& skeleton,
                                              std::string_view name) {
    const auto found = std::ranges::find(skeleton.names, name);
    return found == skeleton.names.end()
               ? -1
               : static_cast<std::int32_t>(found - skeleton.names.begin());
}

[[nodiscard]] inline core::Vec3 position_of(const core::Mat4& m) {
    return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
}

// The entity over this one, or k_no_entity.
[[nodiscard]] inline Entity parent_of(const Registry& registry, Entity entity) {
    const Parent* const parent = registry.try_get<Parent>(entity);
    return parent != nullptr && registry.valid(parent->entity) ? parent->entity : k_no_entity;
}

// Where an entity is now. Its WorldTransform is from the last World::update_transforms, before this
// frame's physics.
[[nodiscard]] inline core::Mat4 matrix_now(const Registry& registry, Entity entity) {
    core::Mat4 matrix;
    for (; entity != k_no_entity; entity = parent_of(registry, entity)) {
        if (const Transform* const own = registry.try_get<Transform>(entity)) {
            matrix = core::transform(own->position, own->rotation, own->scale) * matrix;
        }
    }
    return matrix;
}

// The entity itself or the nearest over it with a Character3D, or k_no_entity.
[[nodiscard]] inline Entity character_of(const Registry& registry, Entity entity) {
    while (entity != k_no_entity && !registry.all_of<Character3D>(entity)) {
        entity = parent_of(registry, entity);
    }
    return entity;
}

} // namespace dream::runtime
