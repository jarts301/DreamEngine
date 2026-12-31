#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/renderer/baked_light.h"
#include "dream/runtime/asset_manager.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

class SceneLoader;

// The light of a room, worked out beforehand by LightBaking (ADR 0187), from a .light file. Its
// loader comes with Renderer::initialize.
struct BakedLightAsset {
    renderer::BakedRoom room;
    // What it was worked out for, in the room's own axes: see BakedLight and renderer::BakedLight.
    core::Vec3 half_size{1.0f, 1.0f, 1.0f};
    float inset = 0.1f;
    core::Vec3 eye;
};

// A room whose light is worked out beforehand: how the light of lamps, the sun and the sky goes
// from wall to wall and around corners, and what smooth things there mirror. It takes the place of
// the environment's light inside the box around its entity, for everything there, what moves
// included. Only where the renderer draws it, such as `forward_hd`.
//
//     [entities.hall.transform]
//     position = [0.0, 2.0, 0.0]            # The room's middle. It may turn; its scale isn't used.
//
//     [entities.hall.baked_light]
//     map = "assets:/light/hall.light"      # Where LightBaking keeps it. The rest are optional.
//     size = [12.0, 4.0, 8.0]               # In meters, from wall to wall.
//     spacing = 1.0                         # From one point where light is kept to the next.
//     fade = 0.25                           # How far outside the box it still shows: less than
//                                           # the walls are thick, and more than half of that.
//     brightness = 1.0
//     reflections = true                    # Also keeps a picture of the room, to mirror,
//     reflection_from = [0.0, 0.0, 0.0]     # seen from here, from the room's middle.
//
// `size`, `spacing`, `reflections` and `reflection_from` are for the next baking, and the rest are
// used as it is drawn. Without its file, the room is drawn as if this weren't there.
struct BakedLight {
    AssetRef<BakedLightAsset> map{};
    std::string file;
    core::Vec3 size{8.0f, 4.0f, 8.0f};
    float spacing = 1.0f;
    float fade = 0.25f;
    float brightness = 1.0f;
    bool reflections = true;
    core::Vec3 reflection_from;
};

// An entity's place and turn without its scale, as its room's light uses it.
[[nodiscard]] core::Mat4 room_to_world(const core::Mat4& entity) noexcept;

// A .light file's bytes, and what one holds. Reading fails for bytes that aren't one.
[[nodiscard]] std::vector<std::byte> write_baked_light(const BakedLightAsset& light);
[[nodiscard]] core::Result<BakedLightAsset> read_baked_light(std::span<const std::byte> file);

// For Renderer: the "baked_light" component and BakedLightAsset's loader.
void register_baked_light(SceneLoader& scenes, AssetManager& assets);

} // namespace dream::runtime
