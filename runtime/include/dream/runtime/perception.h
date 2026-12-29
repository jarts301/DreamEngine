#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/perception/perception.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dream::runtime {

class App;
class DebugLines;
class Physics3D;
class World;

// Lets an entity see and hear others, such as an enemy (ADR 0178). It looks along its own -Z. In
// scene files, all of it optional:
//
//     [entities.guard.watcher]
//     looks_for = ["heroes"]     # From the setting perception.groups. Everyone, if absent.
//     eyes = [0.0, 1.6, 0.0]     # In the entity's own space.
//     sight = 14.0               # Meters.
//     angle = 110.0              # Degrees, from side to side.
//     close = 1.2                # Meters within which it notices anyone.
//     hearing = 1.0              # 0 for deaf.
//     notice_seconds = 0.3
//     forget_seconds = 8.0
//     enabled = true
struct Watcher {
    perception::Senses senses;
    core::Vec3 eyes{0.0f, 1.6f, 0.0f};
    std::uint32_t groups = 0xFFFF'FFFF;
    bool enabled = true;
};

// Someone that watchers can see. In scene files:
//
//     [entities.hero.noticeable]
//     groups = ["heroes"]                        # From the setting perception.groups.
//     points = [0.0, 1.6, 0.0,  0.0, 0.9, 0.0]   # Places on it, three numbers each.
//     visible = 1.0                              # 0 can't be seen, and less than 1 is harder to.
//     enabled = true
struct Noticeable {
    std::vector<core::Vec3> points{{0.0f, 1.6f, 0.0f}, {0.0f, 0.9f, 0.0f}};
    // For the game to change, such as in the dark or behind tall grass.
    float visible = 1.0f;
    std::uint32_t groups = 1;
    bool enabled = true;
};

// What a watcher knows of someone, or of a noise that nobody made.
struct Awareness {
    // k_no_entity for a noise that nobody made.
    Entity entity = k_no_entity;
    // From 0 to 1, when it has noticed them.
    float level = 0.0f;
    bool noticed = false;
    bool sees = false;
    bool hears = false;
    // Where they were last seen or heard, and how long ago, in seconds.
    core::Vec3 position;
    float seconds = 0.0f;
};

// Has Watchers notice Noticeables with the project's perception module. Typical use:
//
//     on_start:   perception.initialize(app);     // before loading scenes
//                 perception.stop_at_walls(&physics, physics.layers({"level"}).value());
//     a step:     perception.make_noise(position, 6.0f, hero);
//     on_update:  world->update_transforms();
//                 perception.update(*world, seconds);
//                 if (const auto known = perception.surest(guard)) { ... }
//
// In the project's configuration:
//
//     [perception]
//     groups = ["heroes", "monsters"]   # Optional, up to 32. What names no group is in the first.
class Perception {
public:
    Perception() = default;
    Perception(const Perception&) = delete;
    Perception& operator=(const Perception&) = delete;

    // Creates the configured perception module, and registers the scene components. Fails if the
    // project lists no module.
    [[nodiscard]] core::Result<void> initialize(App& app);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<perception::Perception> module);

    // Bodies in these layers hide what is behind them. `physics` must outlive this, or be replaced
    // with nullptr, for no walls, as at first.
    void stop_at_walls(const Physics3D* physics,
                       std::uint32_t layers = physics3d::k_all_layers) noexcept {
        m_physics = physics;
        m_walls = layers;
    }

    // Heard in the next update as far as `reach` meters away, and less through walls. `by` is who
    // made it, whom those who hear it then know of.
    void make_noise(core::Vec3 position, float reach, Entity by = k_no_entity);

    // Call once a frame, after World::update_transforms.
    void update(World& world, float seconds);

    // Everyone that a watcher knows something of, the surest first.
    [[nodiscard]] std::vector<Awareness> known(Entity watcher) const;
    [[nodiscard]] std::optional<Awareness> surest(Entity watcher) const;

    // Has a watcher know of someone at once, such as when it is hit or another calls it.
    void tell(Entity watcher, Entity subject, core::Vec3 position);
    void forget(Entity watcher);

    // How far and wide each watcher sees: white, yellow once it suspects something, and red once
    // it has noticed someone.
    void debug_draw(const World& world, DebugLines& lines) const;

private:
    struct NoiseMade {
        core::Vec3 position;
        float reach = 0.0f;
        Entity by = k_no_entity;
    };

    std::unique_ptr<perception::Perception> m_module;
    const Physics3D* m_physics = nullptr;
    std::uint32_t m_walls = physics3d::k_all_layers;
    std::uint64_t m_world = 0;
    std::vector<NoiseMade> m_noises;
    // Kept to reuse their memory.
    std::vector<perception::Watcher> m_watchers;
    std::vector<perception::Subject> m_subjects;
    std::vector<core::Vec3> m_points;
    std::vector<perception::Noise> m_heard;
};

} // namespace dream::runtime
