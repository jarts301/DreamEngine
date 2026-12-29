#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/interaction/interaction.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dream::runtime {

class App;
class Physics3D;
class World;

// Something the player can use, such as a door, a lever or a key on a table. In scene files:
//
//     [entities.lever.interactable]
//     action = "pull"              # Which kind it is, for the game to tell. All are optional.
//     reach = 1.5                  # From how far, in meters.
//     offset = [0.0, 0.2, 0.0]     # Where the player reaches for, in the entity's own space.
//     hold_seconds = 0.0           # How long the button is held. 0 for a press.
//     priority = 0                 # Higher ones go before others in reach.
//     enabled = true
struct Interactable {
    // Not text for the player: a game looks up what to show for it.
    std::string action;
    float reach = 1.5f;
    core::Vec3 offset;
    float hold_seconds = 0.0f;
    std::int32_t priority = 0;
    bool enabled = true;
};

// Published on the App's events when the player has used something.
struct Interacted {
    World* world = nullptr;
    Entity entity = k_no_entity;
    std::string action;
};

// Finds what the player would use now, with the project's interaction module, and uses it when the
// button is pressed or has been held (ADR 0174). Typical use:
//
//     on_start:   interactions.initialize(app);    // before loading scenes
//                 interactions.stop_at_walls(&physics, physics.layers({"level"}).value());
//     on_update:  interactions.update(*world, {chest, camera_forward}, hero,
//                                     input.is_down("use"), seconds);
//                 if (interactions.current() != k_no_entity) { ... show the button }
class Interactions {
public:
    Interactions() = default;
    Interactions(const Interactions&) = delete;
    Interactions& operator=(const Interactions&) = delete;

    // Creates the configured interaction module, and registers the scene component. Fails if the
    // project lists no module.
    [[nodiscard]] core::Result<void> initialize(App& app);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<interaction::Interaction> module);

    // Leaves out what is behind a body in one of these layers, seen from the player. `physics` must
    // outlive this, or be replaced with nullptr, for no walls, as at first.
    void stop_at_walls(const Physics3D* physics,
                       std::uint32_t layers = physics3d::k_all_layers) noexcept {
        m_physics = physics;
        m_walls = layers;
    }

    // Call once a frame, after World::update_transforms. `by` is the player's own entity, whose
    // body is in nobody's way. Publishes Interacted once for each press.
    void update(World& world, const interaction::Player& player, Entity by, bool button_down,
                float seconds);

    // What the player would use, or k_no_entity.
    [[nodiscard]] Entity current() const noexcept {
        return m_current;
    }
    // How much of its hold_seconds the button has been held, from 0 to 1.
    [[nodiscard]] float progress() const noexcept {
        return m_progress;
    }

private:
    [[nodiscard]] bool behind_wall(const World& world, core::Vec3 from, core::Vec3 to, Entity by,
                                   Entity entity) const;

    App* m_app = nullptr;
    std::unique_ptr<interaction::Interaction> m_interaction;
    const Physics3D* m_physics = nullptr;
    std::uint32_t m_walls = physics3d::k_all_layers;
    Entity m_current = k_no_entity;
    float m_held = 0.0f;
    float m_progress = 0.0f;
    bool m_was_down = false;
    // Whether the button went down on m_current, and hasn't used it yet.
    bool m_using = false;
    // Kept to reuse their memory.
    std::vector<interaction::Candidate> m_candidates;
    std::vector<Entity> m_entities;
};

} // namespace dream::runtime
