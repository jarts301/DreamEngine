#pragma once

#include "dream/core/result.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/model.h"
#include "dream/runtime/world.h"
#include "dream/shape_keys/shape_keys.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

class App;
class Renderer;
struct MeshRenderer;

// Shows the shape keys of an entity's model, such as a smile (ADR 0198), for an entity with a
// MeshRenderer. Clips that move them show by themselves, and the game shows more:
//
//     registry.get<Face>(hero).show("smile", 0.8f);
//
// In scene files, all of it optional, so that an empty table shows what the clips move:
//
//     [entities.hero.face]
//     blink = ["blink_l", "blink_r"]   # Shape keys that close the eyes now and then.
//     blink_every = 4.0                # About so many seconds apart.
//     seconds = 0.15                   # How long what the game shows takes to come and go.
//
//     [entities.hero.face.shows]       # At first, by the keys' names in the model.
//     smile = 0.3
struct Face {
    // What the game shows, in place of what the clips do with the same keys: 0 for none of it, and
    // 1 for all. A key that isn't here is the clips' again.
    std::map<std::string, float, std::less<>> shows;
    float seconds = 0.15f;
    std::vector<std::string> blink;
    float blink_every = 4.0f;

    void show(std::string_view key, float weight) {
        if (const auto found = shows.find(key); found != shows.end()) {
            found->second = weight;
        } else {
            shows.emplace(std::string(key), weight);
        }
    }
    void hide(std::string_view key) {
        if (const auto found = shows.find(key); found != shows.end()) {
            shows.erase(found);
        }
    }

    // Set by Faces: how much of each of the model's keys shows, in their order.
    std::vector<float> weights;
    // For each key, what the game shows of it, and how far that is there in place of the clips'.
    struct Own {
        float value = 0.0f;
        float share = 0.0f;
    };
    std::vector<Own> own;
    // Seconds until the next blink, or less than 0 since it began.
    float blink_in = 0.0f;
    std::uint32_t blinks = 0;
    bool started = false;
    // Whether a wrong name was logged already.
    bool warned = false;
};

// Gives models the shapes that their Faces show, with the project's shape_keys module, chosen by
// its list in dream.toml, such as `shape_keys = ["sparse", "null"]`. The renderer draws them once
// initialized, with any renderer module:
//
//     on_start:   renderer.initialize(app);
//                 faces.initialize(app, renderer);    // Before the scene loads.
//     on_update:  animation.update(*world, seconds);
//                 faces.update(*world, seconds);
//
// A model without a Face keeps the shape it was made with. docs/guides/faces.md explains it.
class Faces {
public:
    Faces();
    ~Faces();
    Faces(const Faces&) = delete;
    Faces& operator=(const Faces&) = delete;

    // The renderer must not draw after this is gone.
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer,
                                                std::unique_ptr<shape_keys::ShapeKeys> module);

    // Call once a frame, after Animation::update.
    void update(World& world, float seconds);

    // The names of a model's shape keys, in its file's order.
    [[nodiscard]] static std::vector<std::string_view> key_names(const ModelAsset& model);

    // For the Renderer: the vertices to draw an entity's shaped parts with, or nothing for the
    // model's own. One that isn't `seen` keeps the shape it had.
    struct Shaped {
        rhi::BufferHandle vertices;
        // Since the last frame that was drawn.
        bool changed = false;
    };
    [[nodiscard]] std::optional<Shaped> shaped(const World& world, Entity entity,
                                               const MeshRenderer& mesh, bool seen,
                                               rhi::CommandList& commands);

private:
    // What is kept for each entity whose shape isn't its model's.
    struct Live {
        const ModelAsset* model = nullptr;
        std::uint32_t version = 0;
        std::optional<GpuBuffer> vertices;
        // What the buffer shows.
        std::vector<float> weights;
    };

    rhi::Device* m_device = nullptr;
    std::unique_ptr<shape_keys::ShapeKeys> m_module;
    // By World::id and entity.
    std::map<std::pair<std::uint64_t, std::uint32_t>, Live> m_live;
    WorldLifetimes m_worlds;
    std::vector<shape_keys::Key> m_keys;
    std::vector<std::byte> m_shaped;
};

} // namespace dream::runtime
