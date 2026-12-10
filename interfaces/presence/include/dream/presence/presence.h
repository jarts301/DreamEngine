#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dream::presence {

// What the player's friends see them doing, in a store's friends list or a chat app's (ADR 0096):
// Steam's rich presence, Discord's activity. A game sets a status as it changes, such as on
// entering a level; stores limit how often it may change, so a backend sends at most one update
// per poll, the last one set. Nothing comes back but what was shown, or why not. The engine's
// backends are `null`, which shows nothing, and `local`, which logs the status and keeps it in the
// user folder; a game adds those of its stores as modules of its own (ADR 0083, 0093).

struct Status {
    // The first line, what the player is doing, such as "In level 3".
    std::string details;
    // The second line, such as "2 lives left"; may be empty.
    std::string state;
    // When the activity began, in seconds since 1970 (UTC), for an elapsed time; 0 for none.
    std::int64_t started_at = 0;
    // The player's party, such as 2 of 4; 0 for none.
    std::int32_t party_size = 0;
    std::int32_t party_max = 0;
};

enum class EventKind {
    // `status` is shown now.
    Shown,
    // The status was cleared.
    Cleared,
    // The last update failed, for `message`.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    Status status;
    std::string message;
};

class PresenceService {
public:
    static constexpr std::string_view k_module_interface = "presence";

    virtual ~PresenceService() = default;

    // Whether there is a service behind it. `null` has none, and shows nothing.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Shows `status` from the next poll, replacing what was set before it. Answered with Shown or
    // Failed; several calls between polls are answered once, for the last.
    virtual void set_status(const Status& status) = 0;

    // Shows nothing from the next poll. Answered with Cleared or Failed.
    virtual void clear() = 0;

    // Called once a frame: sends what was set since the last call, and appends the results that
    // arrived to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::presence
