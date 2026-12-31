#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/environment.h"
#include "dream/sky/sky.h"

#include <future>
#include <memory>
#include <optional>

namespace dream::core {
class JobSystem;
} // namespace dream::core

namespace dream::runtime {

class App;
class World;

// A sky worked out from where the sun is (ADR 0185), in place of a picture of one. The world's
// first one is used, with its first DirectionalLight as the sun. In scene files, all optional:
//
//     [entities.sky.sky]
//     haze = 1.0                   # 0 is no dust in the air, 1 a clear day, and 5 a milky one.
//     ground = [0.2, 0.19, 0.17]   # Below the horizon.
//     altitude = 0.0               # Of the scene, in meters.
//     brightness = 1.0             # Of the sky, and not the sun.
//     night = [0.0, 0.0, 0.0]      # What the sky is never darker than.
//     sun_size = 0.53              # How wide the sun's disc is, in degrees. 0 draws none.
//     sun_direction = [0, -1, 0]   # Which way its light travels, if not the light's direction.
//     tints_fog = false            # Gives the scene's fog the colors of the horizon.
//
// It lights the scene through an EnvironmentLight that Skies puts on the same entity. It also gives
// the light the sun's color through the air, so a game only sets the light's direction and
// intensity. With a `sun_direction`, the light is left as it is, such as for a moon.
struct Sky {
    float haze = 1.0f;
    core::Vec3 ground{0.2f, 0.19f, 0.17f};
    float altitude = 0.0f;
    float brightness = 1.0f;
    core::Vec3 night{0.0f, 0.0f, 0.0f};
    float sun_size = 0.53f;
    std::optional<core::Vec3> sun_direction;
    bool tints_fog = false;
};

// Draws skies with the project's sky module, chosen by its `sky` list in dream.toml, such as
// `sky = ["atmosphere", "null"]`:
//
//     on_start:   renderer.initialize(app);
//                 skies.initialize(app);           // Before the scene loads.
//     on_update:  skies.update(world);             // After moving the sun.
//
// A world's first sky is made at once, which takes as long as loading a picture of one. When the
// sun or the air changes, the next one is made on another thread and takes its place some frames
// later. Destroy it before the App stops. docs/guides/sky.md explains it.
class Skies {
public:
    Skies();
    ~Skies();

    Skies(const Skies&) = delete;
    Skies& operator=(const Skies&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, std::unique_ptr<sky::Skies> module);

    void update(World& world);

    // How many skies were made so far.
    [[nodiscard]] int made() const noexcept {
        return m_made;
    }

private:
    // What a sky was made from.
    struct Asked {
        sky::Air air;
        core::Vec3 night;
        core::Vec3 to_sun;
    };
    struct Picture {
        // The sky it is of, and the air it was made for.
        std::shared_ptr<const sky::Sky> sky;
        sky::Air air;
        TextureData texture;
        // The horizon's light all around, and how much more of it there is toward the sun.
        core::Vec3 around;
        core::Vec3 toward_sun;
    };

    // With `sky`, or a new one for the air when it is null.
    [[nodiscard]] static core::Result<Picture> make(sky::Skies& module, core::JobSystem& jobs,
                                                    std::shared_ptr<const sky::Sky> sky,
                                                    const Asked& asked);
    static void paint(core::JobSystem& jobs, const Asked& asked, Picture& picture);
    [[nodiscard]] core::Result<void> show(core::Result<Picture> made);
    [[nodiscard]] core::Result<void> renew(const Asked& now, bool starts);

    std::unique_ptr<sky::Skies> m_module;
    // Shares out the work of a sky.
    std::unique_ptr<core::JobSystem> m_jobs;
    rhi::Device* m_device = nullptr;
    std::shared_ptr<const sky::Sky> m_sky;
    // What m_sky was made for, and the newest picture that was asked for.
    sky::Air m_air;
    std::optional<Asked> m_asked;
    // Uses m_module and m_jobs on its thread, so it is destroyed, which waits for it, before that.
    std::future<core::Result<Picture>> m_next;

    AssetRef<EnvironmentAsset> m_map;
    core::Vec3 m_around;
    core::Vec3 m_toward_sun;
    // Whose sky it is, for a new one to start at once.
    const World* m_world = nullptr;
    Entity m_entity = k_no_entity;
    int m_made = 0;
    bool m_failed = false;
};

} // namespace dream::runtime
