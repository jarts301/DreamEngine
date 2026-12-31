#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/renderer/crowd.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/model.h"
#include "dream/vegetation/vegetation.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
class VirtualFileSystem;
class World;

// The plants of one entity, as Vegetation grew them.
struct GrownPlants {
    std::vector<renderer::CrowdCopy> copies;
    // Their bounds have room for the whole model.
    std::vector<renderer::CrowdCell> cells;
    // The copies on the graphics card, where the renderer has it choose among them.
    std::optional<GpuBuffer> buffer;
};

// Thousands of copies of one model on the ground around the entity (ADR 0191): grass, bushes,
// trees, stones or rubble. The same settings always give the same plants. In scene files, all but
// the model optional:
//
//     [entities.grass.plants]
//     model = "assets:/models/grass.glb"
//     size = [40.0, 40.0]            # The area, in meters along X and Z. The entity may turn it.
//     spacing = 0.5                  # From one to the next, on average.
//     ground = ["hills"]             # The entities whose models they stand on. Without any, they
//                                    # stand level with the entity.
//     keep_off = ["path", "house"]   # None grows over or under these entities' models.
//     scale = [0.8, 1.2]             # The smallest and the largest.
//     lift = 0.0                     # Meters over the ground, for one of scale 1.
//     tilt = 0.0                     # 0 stands upright, 1 square to the ground.
//     steepest = 40.0                # In degrees. None grows on what is steeper,
//     lowest = -1000.0               # lower, such as under water,
//     highest = 1000.0               # or higher.
//     bare = 0.0                     # How much of the area has none, from 0 to 1,
//     patch_size = 6.0               # in patches about this wide.
//     shade = 0.2                    # How much darker the darkest is.
//     tint = [1.0, 1.0, 1.0]
//     seed = 1                       # Another number gives others. Two with the same seed, area
//     and
//                                    # spacing stand in the same places, such as trunks and leaves.
//     reach = 80.0                   # How far from the camera they are drawn,
//     shadow_reach = 25.0            # and how far they cast shadows. 0 casts none.
//
// They are only drawn: nothing bumps into them. A game that wants that reads `grown`.
struct Plants {
    AssetRef<ModelAsset> model;
    core::Vec2 size{20.0f, 20.0f};
    float spacing = 1.0f;
    std::vector<std::string> ground;
    std::vector<std::string> keep_off;
    core::Vec2 scale{0.8f, 1.2f};
    float lift = 0.0f;
    float tilt = 0.0f;
    // In degrees.
    float steepest = 40.0f;
    float lowest = -1000.0f;
    float highest = 1000.0f;
    float bare = 0.0f;
    float patch_size = 6.0f;
    float shade = 0.2f;
    std::uint32_t seed = 1;
    // These may change at any time. After the ones above, call Vegetation::grow_again.
    core::Vec3 tint{1.0f, 1.0f, 1.0f};
    float reach = 80.0f;
    float shadow_reach = 25.0f;
    // From Vegetation::update.
    std::shared_ptr<const GrownPlants> grown;
};

// Grows plants with the project's vegetation module, chosen by its `vegetation` list in dream.toml,
// such as `vegetation = ["instanced", "null"]`:
//
//     on_start:   renderer.initialize(app);
//                 vegetation.initialize(app);      // Before the scene loads.
//     on_update:  world.update_transforms();
//                 vegetation.update(world);
//
// What an entity's plants stand on is looked up once, as it is first seen, so the ground shouldn't
// move. Destroy it before the App stops, and worlds with plants too. docs/guides/nature.md explains
// it.
class Vegetation {
public:
    Vegetation();
    ~Vegetation();

    Vegetation(const Vegetation&) = delete;
    Vegetation& operator=(const Vegetation&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<vegetation::Vegetation> module);

    // Grows what isn't grown yet. Call it after World::update_transforms.
    void update(World& world);

    // Has the entity's plants grow again at the next update, or all of the world's.
    static void grow_again(World& world, Entity entity);
    static void grow_again(World& world);

    // How many plants the last update found grown, over all entities.
    [[nodiscard]] std::size_t count() const noexcept {
        return m_count;
    }

private:
    struct Shape;

    [[nodiscard]] const Shape* shape_of(const std::string& path);
    [[nodiscard]] core::Result<std::shared_ptr<const GrownPlants>>
    grow(const World& world, Entity entity, const Plants& plants);

    std::unique_ptr<vegetation::Vegetation> m_module;
    rhi::Device* m_device = nullptr;
    const VirtualFileSystem* m_files = nullptr;
    // The triangles of the models that plants stand on, by their files.
    std::unordered_map<std::string, std::unique_ptr<Shape>> m_shapes;
    std::size_t m_count = 0;
};

} // namespace dream::runtime
