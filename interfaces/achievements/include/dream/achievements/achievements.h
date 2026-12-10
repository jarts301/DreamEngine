#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <string>
#include <string_view>
#include <vector>

namespace dream::achievements {

// A store's achievements: unlocking them, their progress, and their list (ADR 0094). Stores answer
// later, often after a network round trip, so nothing here waits: a game starts requests, and the
// results arrive as events, gathered once a frame by poll. The engine's backends are `null`, which
// has no achievements, and `local`, which keeps them in the user folder; a game adds those of its
// stores, such as Steam's or Play Games', as modules of its own (ADR 0083, 0093).

struct Achievement {
    // The achievement's name in the store, such as "first_win".
    std::string id;
    bool unlocked = false;
    // From 0 to 1, for achievements unlocked by steps; 1 once unlocked.
    double progress = 0.0;
};

enum class EventKind {
    // `list` holds every achievement, answering request_list.
    Listed,
    // `id` was unlocked, by unlock or by reaching full progress.
    Unlocked,
    // `id` now has `progress`, below 1.
    Progressed,
    // A request about `id`, or the list when `id` is empty, failed, for `message`.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    std::string id;
    double progress = 0.0;
    std::vector<Achievement> list;
    std::string message;
};

class AchievementService {
public:
    static constexpr std::string_view k_module_interface = "achievements";

    virtual ~AchievementService() = default;

    // Whether there is a service behind it. `null` has none: its list is empty, and the rest does
    // nothing.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything between runs.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Asks for every achievement and its state. Answered with Listed.
    virtual void request_list() = 0;

    // Unlocks `id`. Answered with Unlocked, also when it already was, or Failed.
    virtual void unlock(std::string_view id) = 0;

    // Sets the progress of `id`, from 0 to 1; reaching 1 unlocks it. Progress never goes back, so
    // a lower value changes nothing. Answered with Progressed or Unlocked, or Failed.
    virtual void set_progress(std::string_view id, double progress) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::achievements
