#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::level_streaming {

// Decides which parts of a level are in memory while the player walks through it (ADR 0171). It
// only decides: runtime::Level does the loading.

// One part of a level, such as a room or a street.
struct Area {
    std::string name;
    // Where it is, in the world.
    core::Aabb bounds;
    // The areas one can walk to from here, by their place in the list. A door goes both ways.
    std::vector<std::uint32_t> doors;
};

enum class Wish : std::uint8_t {
    Unload,
    // Whatever it is now, loaded or not.
    Keep,
    Load,
};

struct AreaWish {
    Wish wish = Wish::Unload;
    // Of the areas to load, the one with the highest comes first.
    float priority = 0.0f;
};

class LevelStreaming {
public:
    static constexpr std::string_view k_module_interface = "level_streaming";

    virtual ~LevelStreaming() = default;

    // Another level's, or the same ones changed. Forgets where the viewer was.
    virtual void set_areas(std::vector<Area> areas) = 0;

    // What should be loaded with the viewer at `viewer`, `seconds` after the last call. `wishes`
    // has one for each area, in their order.
    virtual void update(core::Vec3 viewer, float seconds, std::span<AreaWish> wishes) = 0;
};

[[nodiscard]] constexpr bool contains(const core::Aabb& box, core::Vec3 point) noexcept {
    return point.x >= box.min.x && point.x <= box.max.x && point.y >= box.min.y &&
           point.y <= box.max.y && point.z >= box.min.z && point.z <= box.max.z;
}

// The area `point` is in, or the smallest of them where several overlap, as a cellar's box may be
// inside a house's.
[[nodiscard]] inline std::optional<std::uint32_t> area_at(std::span<const Area> areas,
                                                          core::Vec3 point) noexcept {
    std::optional<std::uint32_t> found;
    float smallest = 0.0f;
    for (std::size_t index = 0; index < areas.size(); ++index) {
        const core::Aabb& box = areas[index].bounds;
        if (!contains(box, point)) {
            continue;
        }
        const core::Vec3 size = box.max - box.min;
        const float volume = size.x * size.y * size.z;
        if (!found.has_value() || volume < smallest) {
            found = static_cast<std::uint32_t>(index);
            smallest = volume;
        }
    }
    return found;
}

} // namespace dream::level_streaming
