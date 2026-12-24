#pragma once

#include "dream/core/result.h"
#include "dream/player_account/player_account.h"

#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// The project's player_account module, for a game (ADR 0152): the account a player has with a
// store, which OnlineServices links to the game's player, to find them again on another device.
// Initialize it once, call update once a frame, then read what arrived from events():
//
//     [modules.android]
//     player_account = ["play_games", "null"]    # The game's own module (ADR 0093).
//
//     m_account.request_proof(player_account::Ask::Player);
//     ...
//     m_account.update();
//     for (const player_account::Event& event : m_account.events()) {
//         if (event.kind == player_account::EventKind::Proved) {
//             m_online.link_account(event.proof);
//         }
//     }
//
// A project that lists no player_account module has none: a request is answered with Failed.
class PlayerAccount {
public:
    PlayerAccount() = default;

    PlayerAccount(const PlayerAccount&) = delete;
    PlayerAccount& operator=(const PlayerAccount&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void>
    initialize(std::unique_ptr<player_account::PlayerAccountService> service);

    // Gathers the results that arrived since the last call into events().
    void update();

    // What arrived at the last update.
    [[nodiscard]] std::span<const player_account::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a store behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }
    // Which account it proves, such as "google"; empty without one.
    [[nodiscard]] std::string_view account() const {
        return m_service != nullptr ? m_service->account() : std::string_view{};
    }

    // See player_account::PlayerAccountService.
    void request_proof(player_account::Ask ask);

    // Null without a module, or before initialize.
    [[nodiscard]] player_account::PlayerAccountService* service() noexcept {
        return m_service.get();
    }

private:
    std::unique_ptr<player_account::PlayerAccountService> m_service;
    std::vector<player_account::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<player_account::Event> m_unanswered;
};

} // namespace dream::runtime
