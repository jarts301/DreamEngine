#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace dream::save_storage {

// Where a game's saves are kept on the device (ADR 0097): named slots of bytes, each with the
// version of the game's save format it was written in. Unlike the store services, it answers at
// once: a save is small and local, and a game needs to know it was kept before it goes on. The
// game's own format, upgrading old versions, and copies in a store's cloud are the runtime's
// Saves, on top of it. The engine's backends are `local_files`, which keeps two copies of each
// slot with checksums, and `null`, which keeps saves in memory for the run only.

struct SaveInfo {
    // The game's save format the data was written in, from 1.
    std::uint32_t version = 0;
    // What the game wrote with it, to show the player, such as "Level 3, 2 hours".
    std::string description;
    // When it was written, in seconds since 1970 (UTC).
    std::int64_t saved_at = 0;
};

struct Save {
    SaveInfo info;
    std::string data;
    // Whether the latest copy was damaged, as by a crash or power cut while it was written, and an
    // older one was read instead. The game may tell the player that recent progress was lost.
    bool from_backup = false;
};

class SaveStorage {
public:
    static constexpr std::string_view k_module_interface = "save_storage";

    virtual ~SaveStorage() = default;

    // Called once, before anything else. `files` is the game's user folder.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Keeps `data` in `slot`, written in format `version`, with a `description` for the player.
    // Slot names are letters, digits, '_' and '-'. When it fails, the slot keeps what it had.
    [[nodiscard]] virtual core::Result<void> write(std::string_view slot, std::uint32_t version,
                                                   std::string_view data,
                                                   std::string_view description) = 0;

    // The slot's latest good copy. Fails with ErrorCode::NotFound when it was never written or was
    // removed, and with ErrorCode::ParseError when every copy is damaged.
    [[nodiscard]] virtual core::Result<Save> read(std::string_view slot) const = 0;

    // Empties the slot, which reads as never written.
    [[nodiscard]] virtual core::Result<void> remove(std::string_view slot) = 0;
};

} // namespace dream::save_storage
