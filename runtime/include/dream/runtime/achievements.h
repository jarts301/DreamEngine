#pragma once

#include "dream/achievements/achievements.h"
#include "dream/core/result.h"

#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// The project's achievements module, for a game (ADR 0094). Initialize it once, call update once a
// frame, then read what arrived from events():
//
//     [modules.windows]
//     achievements = ["local"]        # Or a store's, from the game's own modules (ADR 0093).
//
//     m_achievements.unlock("first_win");
//     ...
//     m_achievements.update();
//     for (const achievements::Event& event : m_achievements.events()) { ... }
//
// A project that lists no achievements module has none available: the list is empty, and the
// rest does nothing.
class Achievements {
public:
    Achievements() = default;

    Achievements(const Achievements&) = delete;
    Achievements& operator=(const Achievements&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<achievements::AchievementService> service);

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const achievements::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a service behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See achievements::AchievementService.
    void request_list();
    void unlock(std::string_view id);
    void set_progress(std::string_view id, double progress);

    // Null without a module, or before initialize.
    [[nodiscard]] achievements::AchievementService* service() noexcept {
        return m_service.get();
    }

private:
    std::unique_ptr<achievements::AchievementService> m_service;
    std::vector<achievements::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<achievements::Event> m_unanswered;
};

} // namespace dream::runtime
