#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/model.h"
#include "dream/water/water.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace dream::runtime {

class App;
class World;

// A square from -1 to 1 along X and Z and a circle of that size, for renderers that draw water as a
// mesh.
struct FlatWater {
    GpuBuffer vertices;
    GpuBuffer indices;
    std::uint32_t square_indices = 0;
    std::uint32_t circle_indices = 0;
};

// A lake, a pond, a flooded hall or a stretch of sea (ADR 0193), level around its entity. The
// entity may be turned around +Y, and its scale isn't used. In scene files, all optional:
//
//     [entities.lake.water]
//     size = [40.0, 40.0]            # In meters along X and Z.
//     round = false                  # Fills the ellipse inside that size.
//     color = [0.02, 0.1, 0.11]      # What it looks like where it is deep.
//     clarity = 4.0                  # How many meters one sees through it.
//     roughness = 0.05               # Of its surface: more spreads what it mirrors.
//     waves = 0.15                   # From the lowest trough to the highest crest, in meters.
//     wave_length = 6.0              # Of the longest, in meters.
//     direction = [1.0, 0.0, 0.0]    # Where waves go,
//     follows_wind = true            # unless the scene has a wind, which also makes them higher.
//     refraction = 1.0               # How much waves bend what is seen through them.
//     foam = 0.3                     # How deep the water is where foam ends, in meters. 0 has
//     none.
//
// `forward_hd` draws it with waves, what lies under it, foam and reflections; the other renderers
// as a flat, see-through surface.
struct Water {
    core::Vec2 size{20.0f, 20.0f};
    bool round = false;
    core::Vec3 color{0.02f, 0.1f, 0.11f};
    float clarity = 4.0f;
    float roughness = 0.05f;
    float waves = 0.15f;
    float wave_length = 6.0f;
    core::Vec3 direction{1.0f, 0.0f, 0.0f};
    bool follows_wind = true;
    float refraction = 1.0f;
    float foam = 0.3f;
    // From Waters::update: the waves it has now, and the time they are drawn at, in seconds.
    std::vector<water::Wave> raised{};
    double seconds = 0.0;
    std::shared_ptr<const FlatWater> flat{};
};

// Something that lies on the water it is over, such as a barrel, a boat or a lily, and that physics
// doesn't move. Waters::update sets its entity's height and tilt, and leaves its place and which
// way it is turned to the game. In scene files, all optional:
//
//     [entities.boat.floats]
//     over = 0.0              # Meters that its origin is over the water.
//     size = [1.0, 1.0]       # How wide and long it is: waves shorter than that don't tilt it.
struct Floats {
    float over = 0.0f;
    core::Vec2 size{1.0f, 1.0f};
};

// Moves water and what floats on it, with the project's water module, chosen by its `water` list in
// dream.toml, such as `water = ["waves", "null"]`:
//
//     on_start:   renderer.initialize(app);
//                 waters.initialize(app);          // Before the scene loads.
//     on_update:  waters.update(world, seconds);   // Before World::update_transforms.
//
// `seconds` is the game's time since it started, which stops when the game does.
// docs/guides/nature.md explains it.
class Waters {
public:
    Waters();
    ~Waters();

    Waters(const Waters&) = delete;
    Waters& operator=(const Waters&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, std::unique_ptr<water::Waves> module);

    // Without `carry`, only the water moves. An editor does so, since what the waves do to the
    // things on them mustn't get into the scene it saves.
    void update(World& world, double seconds, bool carry = true);

    struct Spot {
        // Of the surface, in the world.
        float height = 0.0f;
        // Of length 1.
        core::Vec3 normal{0.0f, 1.0f, 0.0f};
        // How far under the surface the place asked for is, below 0 over it.
        float depth = 0.0f;
        Entity water = k_no_entity;
    };
    // The water over or under a place, as last drawn: the highest where there is more than one, or
    // none. For swimming, splashes, or pushing up a body that physics moves.
    [[nodiscard]] static std::optional<Spot> at(const World& world, core::Vec3 place);

private:
    std::unique_ptr<water::Waves> m_module;
    std::shared_ptr<const FlatWater> m_flat;
    bool m_failed = false;
};

} // namespace dream::runtime
