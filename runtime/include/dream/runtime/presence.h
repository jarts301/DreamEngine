#pragma once

#include "dream/core/result.h"
#include "dream/presence/presence.h"

#include <memory>
#include <span>
#include <vector>

namespace dream::runtime {

class App;

// The project's presence module, for a game (ADR 0096). Initialize it once, set a status as the
// game changes, and call update once a frame, which sends it:
//
//     [modules.windows]
//     presence = ["local"]            # Or a store's, from the game's own modules (ADR 0093).
//
//     m_presence.set_status({.details = "In level 3", .state = "2 lives left"});
//     ...
//     m_presence.update();
//
// A project that lists no presence module shows nothing.
class Presence {
public:
    Presence() = default;

    Presence(const Presence&) = delete;
    Presence& operator=(const Presence&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<presence::PresenceService> service);

    // Sends what was set since the last call, and gathers the results into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const presence::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a service behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See presence::PresenceService.
    void set_status(const presence::Status& status);
    void clear();

    // Null without a module, or before initialize.
    [[nodiscard]] presence::PresenceService* service() noexcept {
        return m_service.get();
    }

private:
    std::unique_ptr<presence::PresenceService> m_service;
    std::vector<presence::Event> m_events;
};

} // namespace dream::runtime
