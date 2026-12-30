#pragma once

#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/navigation/navigation.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
class DebugLines;
class World;

// Lets a Character3D walk by itself to where it is told, around walls and others (ADR 0177). In
// scene files:
//
//     [entities.guard.navigator]
//     kind = "person"      # Which of the project's walkers it is. All are optional.
//     speed = 1.5          # Meters per second.
//     turn_speed = 360.0   # Degrees per second that it turns to where it walks, or 0 for never.
//     reach = 0.3          # How near its goal it stops, in meters.
//
//     registry.get<Navigator>(guard).go_to(place);
struct Navigator {
    enum class State : std::uint8_t {
        Idle, // Told to go nowhere.
        Walking,
        Arrived,
        Blocked, // As near as it can get, or it can't get anywhere. It goes on trying.
    };

    std::uint32_t kind = 0;
    float speed = 1.5f;
    float turn_speed_radians = 6.2831853f;
    // How near its goal it stops, in meters.
    float reach = 0.3f;

    std::optional<core::Vec3> goal;

    // Set by Navigation::update.
    State state = State::Idle;
    std::vector<core::Vec3> corners;

    // Call it as often as you like, such as each frame after someone who moves.
    void go_to(core::Vec3 place) {
        if (!goal.has_value()) {
            state = State::Walking;
        }
        goal = place;
    }
    // Leaves Character3D::walk alone from the next update on, once it has stopped it.
    void stop() {
        goal.reset();
    }

    // For Navigation.
    struct Progress {
        core::Vec3 planned_for;
        std::uint64_t version = 0;
        // Since it last looked for a way, in seconds.
        float age = 0.0f;
        bool has_plan = false;
        bool whole = false;
        std::size_t next = 0;
        // To notice that it is stuck.
        core::Vec3 was_at;
        float since = 0.0f;
        int stuck = 0;
        bool walks = false;
    } progress;
};

// Closes a way while it is enabled, such as a door or a barricade, which bodies that move don't by
// themselves. A box around the entity, which it follows. In scene files:
//
//     [entities.door.navigation_blocker]
//     half_extents = [0.6, 1.1, 0.1]
//     offset = [0.0, 0.0, 0.0]
//     enabled = true
struct NavigationBlocker {
    core::Vec3 half_extents{0.5f, 1.0f, 0.5f};
    core::Vec3 offset;
    bool enabled = true;
};

// Finds ways through the level with the project's navigation module, and walks Navigators along
// them. The level is every static body of physics, so areas that load and unload change the ways as
// they come and go. Typical use:
//
//     on_start:   physics.initialize(app); navigation.initialize(app);   // before loading scenes
//                 ... load the scene ...
//                 navigation.finish(*world);           // so that the first ways are there
//     on_update:  navigation.update(*world, seconds);  // before the next Physics3D::step
//
// In the project's configuration, all of it optional:
//
//     [navigation]
//     layers = ["level"]           # Only bodies in these of physics3d.layers. All, if absent.
//
//     [navigation.walkers.person]  # Each kind of walker, as its `character` has it. Without any,
//     radius = 0.35                # there is one with these sizes.
//     height = 1.8
//     step_height = 0.4
//     max_slope = 45.0
class Navigation {
public:
    Navigation() = default;
    Navigation(const Navigation&) = delete;
    Navigation& operator=(const Navigation&) = delete;

    // Creates the configured navigation module, and registers the scene components. Fails if the
    // project lists no module.
    [[nodiscard]] core::Result<void> initialize(App& app);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<navigation::Navigation> module);

    // Takes in what changed of the level, and has each Navigator walk on: it sets its Character3D's
    // `walk`, and turns it.
    void update(World& world, float seconds);
    // Waits until the level as it is now has been looked at.
    void finish(World& world);

    // The kind with this name, or nothing.
    [[nodiscard]] std::optional<std::uint32_t> kind(std::string_view name) const;

    // For a game that asks for itself. Null before initialize.
    [[nodiscard]] navigation::Navigation* module() noexcept {
        return m_module.get();
    }

    // Where a kind can go, in blue, and each Navigator's way, in yellow.
    void debug_draw(const World& world, DebugLines& lines, std::uint32_t kind = 0) const;

private:
    struct Piece {
        navigation::PieceHandle handle;
        core::Vec3 position;
        core::Quat rotation;
        // The body or the blocker's box that it was made for.
        physics3d::BodyHandle body;
        core::Vec3 half_extents;
        // For a blocker: whether it moved in the last frame, and where it was then.
        core::Vec3 last;
        bool is_blocker = false;
        // Whether its entity was there in this update.
        bool seen = false;
    };

    void read_level(World& world);
    void read_bodies(const Registry& registry);
    void read_blockers(const Registry& registry);
    void drop_unseen();
    void walk(World& world, float seconds);
    void plan(const core::Vec3& at, Navigator& navigator);

    std::unique_ptr<navigation::Navigation> m_module;
    std::vector<navigation::WalkerKind> m_kinds;
    std::uint32_t m_layers = physics3d::k_all_layers;
    std::uint64_t m_world = 0;
    std::unordered_map<Entity, Piece> m_pieces;
    std::unordered_map<Entity, Piece> m_blockers;
    // Kept to reuse their memory.
    std::vector<navigation::Mover> m_movers;
    std::vector<Entity> m_walking;
};

} // namespace dream::runtime
