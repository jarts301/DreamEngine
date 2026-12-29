#pragma once

#include "dream/core/result.h"
#include "dream/runtime/ecs.h"
#include "dream/world_state/world_state.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
class World;

// An entity that a Level brings back as the player left it: gone if it was destroyed or taken out
// of its area, and else where it was, with the values the game kept for it. In scene files:
//
//     [entities.key.remembered]
//     place = true      # Optional: whether it comes back where it was left, or where the scene
//                       # has it.
struct Remembered {
    bool place = true;
    // What its values are kept under. Set by the Level, or its name for one of no area.
    std::string key;
};

// What a game remembers of its world, kept by the project's world_state module (ADR 0173). Typical
// use, with a Level:
//
//     on_start:   memory.initialize(app);     // before loading scenes
//                 level.remember_in(&memory);
//                 level.open(...);
//     a chest:    memory.set(world, chest, "open", true);
//     AreaLoaded: if (memory.is_set(world, chest, "open")) { ... show it open }
//     saving:     level.note_places(); saves.save("slot1", memory.write());
//     loading:    level.close(); memory.read(loaded.data); level.open(...);
//     a new game: level.close(); memory.clear(); level.open(...);
class WorldMemory {
public:
    WorldMemory() = default;
    WorldMemory(const WorldMemory&) = delete;
    WorldMemory& operator=(const WorldMemory&) = delete;

    // Creates the configured world_state module, and registers the scene component. Fails if the
    // project lists no module.
    [[nodiscard]] core::Result<void> initialize(App& app);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<world_state::WorldState> state);

    // A value of an entity that has Remembered. Setting one of another entity does nothing, which
    // the log says.
    void set(const World& world, Entity entity, std::string_view name, world_state::Value value);
    [[nodiscard]] std::optional<world_state::Value> get(const World& world, Entity entity,
                                                        std::string_view name) const;
    // Whether that value is true.
    [[nodiscard]] bool is_set(const World& world, Entity entity, std::string_view name) const;

    // A value of the whole game, such as how far its story is.
    void set(std::string_view name, world_state::Value value);
    [[nodiscard]] std::optional<world_state::Value> get(std::string_view name) const;

    // Everything, as text for the game's save, and back. Reading fails, changing nothing, when the
    // text is damaged. Areas that are loaded don't change, so close the level first.
    [[nodiscard]] std::string write() const;
    [[nodiscard]] core::Result<void> read(std::string_view text);
    void clear();

    // For Level. An area's key is its level's and its own name; `name` is an entity's.
    [[nodiscard]] bool is_gone(std::string_view area, std::string_view name) const;
    // Puts back one that just loaded.
    void restore(World& world, Entity entity, std::string_view area, std::string_view name);
    // Notes how those restored are now. With `leaving`, the area is about to go.
    void note(const World& world, std::string_view area, bool leaving);
    // The area never got whole, so nothing about it is noted.
    void forget_loading(std::string_view area);

private:
    struct Watched {
        Entity entity = k_no_entity;
        std::string key;
    };

    std::unique_ptr<world_state::WorldState> m_state;
    // The remembered entities of each area that is loaded, by its key.
    std::unordered_map<std::string, std::vector<Watched>> m_watched;
};

} // namespace dream::runtime
