#pragma once

#include "dream/core/result.h"
#include "dream/leaderboards/leaderboards.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// The project's leaderboards module, for a game (ADR 0095). Initialize it once, call update once a
// frame, then read what arrived from events():
//
//     [modules.windows]
//     leaderboards = ["local"]        # Or a store's, from the game's own modules (ADR 0093).
//
//     m_leaderboards.submit("distance", meters);
//     m_leaderboards.request_scores("distance", leaderboards::Range::Top, 10);
//     ...
//     m_leaderboards.update();
//     for (const leaderboards::Event& event : m_leaderboards.events()) { ... }
//
// A project that lists no leaderboards module has none available: boards are empty, and
// submitting does nothing.
class Leaderboards {
public:
    Leaderboards() = default;

    Leaderboards(const Leaderboards&) = delete;
    Leaderboards& operator=(const Leaderboards&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<leaderboards::LeaderboardService> service);

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const leaderboards::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a service behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See leaderboards::LeaderboardService.
    void submit(std::string_view board, std::int64_t score);
    void request_scores(std::string_view board, leaderboards::Range range, std::size_t count);

    // Null without a module, or before initialize.
    [[nodiscard]] leaderboards::LeaderboardService* service() noexcept {
        return m_service.get();
    }

private:
    std::unique_ptr<leaderboards::LeaderboardService> m_service;
    std::vector<leaderboards::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<leaderboards::Event> m_unanswered;
};

} // namespace dream::runtime
