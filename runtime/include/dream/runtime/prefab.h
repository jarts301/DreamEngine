#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

// Prefabs (ADR 0175): a group of entities in a scene file of its own, which other scenes use as
// often as they like. A change to the file changes every copy.
//
//     [entities.lamp_1]
//     prefab = "assets:/prefabs/lamp.toml"
//
//     [entities.lamp_1.transform]
//     position = [4.0, 0.0, 2.0]
//
//     [entities.lamp_1.overrides.bulb.point_light]   # For this copy alone.
//     intensity = 3.0
//
// The prefab's entities are inside lamp_1, named "lamp_1/bulb" and so on. A prefab may use others:
// "street/lamp_1/bulb". The scene loader does this before it builds anything, so to everything
// else they are entities like any other.

// Between the names of an entity and of the prefab's copy it is in.
inline constexpr char k_prefab_separator = '/';

// Reads a prefab's file by its virtual path, without expanding it.
using PrefabReader =
    std::function<core::Result<std::shared_ptr<const core::Config>>(std::string_view path)>;

// Whether any of the scene's entities is a prefab's copy.
[[nodiscard]] bool has_prefabs(const core::Config& scene);

// The scene's entities, with those of the prefabs it uses in place. Adds each prefab's path to
// `used`, once. Fails when a file can't be read, one uses itself, or an override names an entity
// that the prefab doesn't have.
[[nodiscard]] core::Result<core::Config>
expand_prefabs(const core::Config& scene, const PrefabReader& read, std::vector<std::string>& used);

} // namespace dream::runtime
