#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::leaderboards {

// A store's leaderboards: submitting scores and reading the best ones (ADR 0095). As with
// achievements (ADR 0094), nothing waits: a game starts requests, and the results arrive as
// events, gathered once a frame by poll. Whether a board ranks high or low scores first is the
// board's own setting, in the store or in the configuration. The engine's backends are `null`,
// which has no boards, and `local`, which keeps them in the user folder; a game adds those of its
// stores as modules of its own (ADR 0083, 0093).

struct Entry {
    // The player's name as the store shows it.
    std::string player;
    std::int64_t score = 0;
    // From 1, the board's best.
    std::int64_t rank = 0;
    // Whether this is the player of this device.
    bool is_player = false;
};

// Which entries request_scores asks for.
enum class Range {
    // The board's best.
    Top,
    // Those around the player's best, the player's in the middle.
    AroundPlayer,
};

enum class EventKind {
    // `entries` answers request_scores for `board`, best first; `player` is the player's best,
    // if they have one there.
    Scores,
    // A score was submitted to `board`; `player` is the player's best there now, which is the
    // score only if it beat the one before.
    Submitted,
    // A request about `board` failed, for `message`.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    std::string board;
    std::vector<Entry> entries;
    std::optional<Entry> player;
    std::string message;
};

class LeaderboardService {
public:
    static constexpr std::string_view k_module_interface = "leaderboards";

    virtual ~LeaderboardService() = default;

    // Whether there is a service behind it. `null` has none: its boards are empty, and submitting
    // does nothing.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request. `files` is the game's user folder, for a backend that keeps
    // anything between runs.
    [[nodiscard]] virtual core::Result<void> start(const core::UserFiles& files) = 0;

    // Submits a score to `board`. Answered with Submitted or Failed.
    virtual void submit(std::string_view board, std::int64_t score) = 0;

    // Asks for up to `count` entries of `board`. Answered with Scores or Failed.
    virtual void request_scores(std::string_view board, Range range, std::size_t count) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::leaderboards
