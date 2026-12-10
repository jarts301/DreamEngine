#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dream::cloud_saves {

// A store's saves in the cloud, shared by the player's devices (ADR 0095). As with achievements
// (ADR 0094), nothing waits: a game starts requests, and the results arrive as events, gathered
// once a frame by poll. Saves are named slots of bytes the game writes as it likes. When another
// device saved a slot since this one last loaded or saved it, saving reports a conflict instead,
// and the game asks the player which copy to keep. The engine's backends are `null`, which has no
// cloud, and `local`, which keeps the slots in the user folder; a game adds those of its stores as
// modules of its own (ADR 0083, 0093).

struct Slot {
    // The slot's name, such as "slot1" or "autosave": letters, digits, '_' and '-'.
    std::string name;
    // What the game wrote with it, to show the player, such as "Level 3, 2 hours".
    std::string description;
    // When it was saved, in seconds since 1970 (UTC), from the clock of the device that saved it.
    std::int64_t saved_at = 0;
    // Its size in bytes.
    std::uint64_t size = 0;
};

// Which copy resolve keeps.
enum class Keep {
    // The one this device tried to save: it replaces the cloud's.
    Mine,
    // The cloud's: this device's is dropped, and the cloud's is loaded.
    Theirs,
};

enum class EventKind {
    // `slots` holds every slot, answering request_list.
    Listed,
    // `slot` was loaded: `data` is what was saved, `info` describes it.
    Loaded,
    // `slot` has never been saved, answering load.
    Missing,
    // `slot` was saved; `info` describes it.
    Saved,
    // `slot` was saved by another device since this one last loaded or saved it, so it was not
    // saved: `info` and `data` are the cloud's copy. The game calls resolve with the copy to keep.
    Conflict,
    // `slot` was removed, answering remove, also when it didn't exist.
    Removed,
    // A request about `slot`, or the list when `slot` is empty, failed, for `message`.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    std::string slot;
    Slot info;
    std::string data;
    std::vector<Slot> slots;
    std::string message;
};

class CloudSaveService {
public:
    static constexpr std::string_view k_module_interface = "cloud_saves";

    virtual ~CloudSaveService() = default;

    // Whether there is a cloud behind it. `null` has none: there are no slots, and saving fails.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything between runs.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Asks for every slot, without its data. Answered with Listed or Failed.
    virtual void request_list() = 0;

    // Loads `slot`. Answered with Loaded, Missing or Failed.
    virtual void load(std::string_view slot) = 0;

    // Saves `data` to `slot`, with a `description` for the player. Answered with Saved, Conflict
    // or Failed.
    virtual void save(std::string_view slot, std::string_view data,
                      std::string_view description) = 0;

    // Settles the Conflict reported for `slot`. Answered with Saved for Keep::Mine, Loaded for
    // Keep::Theirs, or Failed, also when `slot` has no conflict.
    virtual void resolve(std::string_view slot, Keep keep) = 0;

    // Removes `slot`. Answered with Removed or Failed.
    virtual void remove(std::string_view slot) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::cloud_saves
