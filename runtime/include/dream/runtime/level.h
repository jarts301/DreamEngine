#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/level_streaming/level_streaming.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/sight.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class SceneLoad;
class World;
class WorldMemory;
struct ScenesChanged;

// On every entity of an area's scene, for a game to tell where one belongs. Give it to an entity
// made while playing, and it goes with the area too; take it away, and the entity stays.
struct InArea {
    std::uint32_t area = 0;
};

enum class AreaState : std::uint8_t {
    Unloaded,
    Loading,
    // All its entities are in the world, with everything they use.
    Ready,
    Unloading,
    // Its scene couldn't load, which the log says. It is tried again once the player has been away.
    Failed,
};

// Published on the App's events. The first once an area is Ready; the second while its entities are
// still there, for a game to write down what it wants to remember.
struct AreaLoaded {
    World* world = nullptr;
    std::string name;
    std::uint32_t area = 0;
};
struct AreaUnloading {
    World* world = nullptr;
    std::string name;
    std::uint32_t area = 0;
};

// A level made of areas that load and unload around the player while the game runs (ADR 0171).
// Which ones is the project's level_streaming module's choice. A level is a TOML file:
//
//     [areas.hall]
//     scene = "assets:/scenes/hall.toml"
//     min = [-6.0, 0.0, 0.0]      # Its box, in the world, which decides where the player is.
//     max = [6.0, 4.0, 12.0]
//     doors = ["corridor"]        # The areas one can walk to from here, named on either side.
//     always = false              # Whether it stays loaded whatever the module says.
//
//     [openings.hall_door]        # Optional: what one can see through, for the project's
//     between = ["hall", "corridor"]      # visibility module (ADR 0172).
//     min = [-1.0, 0.0, 0.0]      # Around the hole. It may be flat.
//     max = [1.0, 2.4, 0.0]
//
// Without openings nothing is hidden. With some, an area is seen only through them; areas joined by
// a door that has none are taken to see all of each other.
//
// All of the scenes share the world's coordinates and one World, which also holds what belongs to
// no area, such as the player, the camera and the sun. A scene in a bundle (ADR 0047) has its
// bundle mounted while its area is loaded, unless the game mounted it before. Typical use:
//
//     on_start:   level.initialize(app); load the base scene; level.open(path, *world);
//                 level.update(hero_position, 0.0f); level.finish_loading();
//     on_update:  level.update(hero_position, seconds);
//                 a door opens only while level.is_ready("corridor");
//     on_stop:    level.close();
class Level {
public:
    Level();
    ~Level();
    Level(const Level&) = delete;
    Level& operator=(const Level&) = delete;

    // Creates the configured level_streaming module. Fails if the project lists none.
    [[nodiscard]] core::Result<void> initialize(App& app);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<level_streaming::LevelStreaming> streaming);

    // Reads the level file, and loads nothing yet. Closes the level before it. `world` must outlive
    // the level, or close() come first.
    [[nodiscard]] core::Result<void> open(std::string_view path, World& world);
    // Takes every area's entities away at once.
    void close();

    // Call once a frame, with where the player is. Loads one area at a time, within the time that
    // the App's `loading.milliseconds` leaves.
    void update(core::Vec3 viewer, float seconds);
    // Loads all that the last update wanted before it returns, such as behind a black screen.
    void finish_loading();

    [[nodiscard]] std::span<const level_streaming::Area> areas() const noexcept {
        return m_areas;
    }
    [[nodiscard]] std::optional<std::uint32_t> find(std::string_view name) const;
    [[nodiscard]] std::optional<std::uint32_t> area_at(core::Vec3 point) const {
        return level_streaming::area_at(m_areas, point);
    }
    // Unloaded for a name the level doesn't have.
    [[nodiscard]] AreaState state(std::string_view name) const;
    [[nodiscard]] bool is_ready(std::string_view name) const {
        return state(name) == AreaState::Ready;
    }
    // Loads an area and keeps it whatever the module says, such as the one a cutscene ends in,
    // until told not to. Does nothing for a name the level doesn't have.
    void keep(std::string_view name, bool keep = true);

    // What the camera sees of the areas, for Renderer::set_sight. Does nothing if the project lists
    // no visibility module.
    [[nodiscard]] Sight& sight() noexcept {
        return m_sight;
    }
    // Whether one can see through an opening, such as while its door isn't shut. They start open.
    // Does nothing for a name the level doesn't have.
    void set_open(std::string_view opening, bool open);

    // Brings areas back as the player left them, with what `memory` keeps (ADR 0173). Call it
    // before open. It must outlive the level, or be replaced with nullptr, for areas that are
    // always new.
    void remember_in(WorldMemory* memory);
    // Notes how the areas that are loaded are now, to call before saving. One that unloads is noted
    // anyway.
    void note_places();

private:
    struct Status {
        std::string scene;
        // Of the scene, empty for the base's.
        std::string bundle;
        bool always = false;
        bool keep = false;
        AreaState state = AreaState::Unloaded;
        // Those still to destroy, while Unloading.
        std::vector<Entity> leaving;
    };

    void reload(const ScenesChanged& changed);
    [[nodiscard]] level_streaming::AreaWish wish_of(std::uint32_t area) const;
    [[nodiscard]] std::optional<std::uint32_t> next_to_load() const;
    void unload(std::uint32_t area);
    void unload_some(double seconds);
    void load_some(double seconds);
    void cancel_load();
    void set_unloaded(std::uint32_t area, AreaState state);
    // What the area's things are remembered under.
    [[nodiscard]] std::string memory_key(std::uint32_t area) const;

    App* m_app = nullptr;
    std::unique_ptr<level_streaming::LevelStreaming> m_streaming;
    Subscription m_on_scenes_changed;

    World* m_world = nullptr;
    std::weak_ptr<const void> m_world_lifetime;
    std::vector<level_streaming::Area> m_areas;
    std::vector<Status> m_status;
    std::vector<level_streaming::AreaWish> m_wishes;
    Sight m_sight;
    std::vector<std::string> m_openings;
    WorldMemory* m_memory = nullptr;
    std::string m_path;
    // The bundles to unmount with their last area.
    std::vector<std::string> m_mounted;
    // The area whose scene is on its way.
    std::optional<std::uint32_t> m_loading;
    std::unique_ptr<SceneLoad> m_load;
};

} // namespace dream::runtime
