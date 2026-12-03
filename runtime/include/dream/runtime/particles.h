#pragma once

#include "dream/core/result.h"
#include "dream/particles/particles.h"
#include "dream/renderer/scene_renderer.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::runtime {

class App;

// Gives off particles from its entity, placed and turned by the entity's transform (ADR 0038).
// Particles::update moves them on; the renderer draws them. Change `desc` at any time: the emitter
// starts again with the new settings.
struct ParticleEmitter {
    particles::EmitterDesc desc;
    // sRGB colors with straight alpha, multiplied by each particle's color. Without one, particles
    // are soft round dots.
    AssetRef<TextureAsset> texture;
    renderer::ParticleBlend blend = renderer::ParticleBlend::Alpha;
    // Whether new particles are born. Those alive carry on either way.
    bool emitting = true;
    // How fast time passes for it: 0 holds its particles still.
    float time_scale = 1.0f;

    // Its live particles in world space, as the last update left them: what the renderer draws.
    std::vector<renderer::ParticleQuad> particles;
    // With trail_seconds, each particle's trail, as the renderer draws them (ADR 0057).
    std::vector<renderer::TrailPoint> trail_points;
    std::vector<std::uint32_t> trail_lengths;
    // With a module that moves particles on the GPU (ADR 0066), in place of `particles`: the
    // module and its emitter, which the Renderer asks for the frame's particles as it draws.
    particles::ParticleSystem* gpu_system = nullptr;
    particles::EmitterHandle gpu_emitter;
};

// A ribbon left behind its entity as it moves (ADR 0057): a sword's swipe, a comet's tail, a
// rocket's exhaust. Particles::update keeps where the entity was over the last `seconds`, and the
// renderer draws a ribbon facing the camera through those points, `width` and `color` at the
// entity, changing evenly to `end_width` and `end_color` at the oldest. A scene writes it as
//
//     [entities.comet.trail]
//     seconds = 0.6              # All optional.
//     width = 0.3
//     end_width = 0.0
//     color = [1.0, 0.8, 0.4]
//     alpha = 1.0
//     end_color = [1.0, 0.3, 0.1]
//     end_alpha = 0.0
//     min_distance = 0.05        # A new point once the entity has moved this far.
//     texture = "assets:/textures/streak.png"   # Optional: soft-edged without one.
//     blend = "additive"         # Or "alpha".
//     emitting = true            # Off, it adds no points, and fades away as they age.
struct Trail {
    float seconds = 0.5f;
    float width = 0.2f;
    float end_width = 0.0f;
    core::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 end_color{1.0f, 1.0f, 1.0f, 0.0f};
    float min_distance = 0.05f;
    AssetRef<TextureAsset> texture;
    renderer::ParticleBlend blend = renderer::ParticleBlend::Additive;
    bool emitting = true;

    // Where it was, oldest first, and how long ago, kept by Particles::update.
    struct Point {
        core::Vec3 position;
        float age = 0.0f;
    };
    std::vector<Point> history;
    // What the renderer draws: the history and where the entity is now.
    std::vector<renderer::TrailPoint> points;
    std::uint32_t length = 0;
};

// A particle effect kept in a file of its own (ADR 0056), such as "assets:/effects/campfire.effect",
// so scenes share it: its emitters, each placed from the effect's middle, and a light that glows
// with it. docs/guides/particles.md shows the file:
//
//     [emitters.flames]          # Each emitter takes the settings of "particle_emitter",
//     blend = "additive"         # and `position`, from the effect's middle.
//     rate = 80.0
//
//     [light]                    # Optional: a point light, with its own `position`.
//     color = [1.0, 0.5, 0.15]
//
// Load it after Renderer::initialize and Particles::initialize, which registers its loader.
struct ParticleEffectAsset {
    struct Part {
        std::string name;
        ParticleEmitter emitter;
        core::Vec3 position;
    };
    // In order of their names.
    std::vector<Part> emitters;
    std::optional<PointLight> light;
    core::Vec3 light_position;
};

// Gives its entity a particle effect from a file: the effect's emitters, and its light, as children
// named after them, placed and turned with the entity. A scene writes it as
//
//     [entities.campfire.particle_effect]
//     file = "assets:/effects/campfire.effect"
//     emitting = true              # Optional, for every emitter.
//     time_scale = 1.0
//
// When the file changes and hot reloading reloads it, Particles::update makes the children again.
struct ParticleEffect {
    AssetRef<ParticleEffectAsset> effect;
    bool emitting = true;
    float time_scale = 1.0f;

    // The children made from the effect, and the effect's version they were made from.
    std::vector<Entity> parts;
    std::uint32_t built_version = 0;
    bool built = false;
};

// Makes the children of `entity`'s ParticleEffect, removing those it made before: what loading it
// from a scene does, and Particles::update when its file has been reloaded.
[[nodiscard]] core::Result<void> build_particle_effect(World& world, Entity entity);

// Moves particle emitters on with the project's particles module, chosen by its `particles` list
// in dream.toml, such as `particles = ["gpu", "cpu", "null"]` (ADR 0038, 0066): the first listed
// that works with the game's device is used. Games call update once per frame, after the world's
// transforms and before rendering:
//
//     on_start:   renderer.initialize(app);           // First: it loads particle textures.
//                 particles.initialize(app);
//     on_update:  world->update_transforms();
//                 particles.update(*world, time.delta_seconds);
//
// initialize lets scene files use the components "particle_emitter", "particle_effect" and "trail",
// and loads effect files (ADR 0056); docs/guides/particles.md lists their settings and explains how
// to make effects:
//
//     [entities.campfire.particle_emitter]
//     texture = "assets:/textures/flame.png"   # Optional: soft dots without one.
//     blend = "additive"                       # Or "alpha", the default.
//     rate = 40.0
//     lifetime = [0.6, 1.0]                    # A number, or [min, max] for each particle.
//     shape = "cone"
//     speed = [0.8, 1.4]
//     size = [0.3, 0.5]
//     end_size = 0.2
//     start_color = [3.0, 1.2, 0.3]
//     end_color = [1.0, 0.2, 0.05]
//     end_alpha = 0.0
class Particles {
public:
    Particles();
    ~Particles();

    Particles(const Particles&) = delete;
    Particles& operator=(const Particles&) = delete;

    // Creates the configured particles module. Game::on_start is the place for it, after
    // Renderer::initialize and before any scene with particle emitters loads.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<particles::ParticleSystem> system);

    // Moves every emitter of the world on by `seconds`, each by its time scale.
    void update(World& world, double seconds);

    // The same in steps of 1/60 s, for effects that should already be under way when a scene
    // appears, and for screenshot checks, which need the same particles every run.
    void warm_up(World& world, double seconds);

    // Gives off `count` particles at once from the entity's emitter, as an explosion or a hit
    // does. Nothing happens if it has none, or before its first update.
    void burst(World& world, Entity entity, std::uint32_t count);

    // Removes the entity's particles and starts its emitter's first cycle again.
    void restart(World& world, Entity entity);

    // Whether the entity's emitter doesn't loop, has ended, and its last particle has died: a
    // finished one-off effect, whose entity the game can now remove.
    [[nodiscard]] bool finished(const World& world, Entity entity) const;

    // Null until initialized.
    [[nodiscard]] particles::ParticleSystem* system() noexcept {
        return m_system.get();
    }

private:
    // One emitter of the module, kept while its entity is seen each update.
    struct Live {
        particles::EmitterHandle emitter;
        // The settings it was made with, to see when they change.
        particles::EmitterDesc desc;
        std::uint64_t seen = 0;
    };
    // By World::id and entity.
    using Key = std::pair<std::uint64_t, std::uint32_t>;

    [[nodiscard]] Live* find(const World& world, Entity entity);
    [[nodiscard]] const Live* find(const World& world, Entity entity) const;
    void release(Live& live);

    std::unique_ptr<particles::ParticleSystem> m_system;
    std::map<Key, Live> m_live;
    WorldLifetimes m_worlds;
    std::uint64_t m_update = 0;
    // Moves Trail components on: their points age and go, and new ones are added where their
    // entities have moved.
    void update_trails(World& world, double seconds);
    // The most points a Trail keeps; with more, the oldest go first.
    static constexpr std::size_t k_max_trail_history = 256;

    // Effects to make again this update, kept to avoid allocating.
    std::vector<Entity> m_reloaded_effects;
};

} // namespace dream::runtime
