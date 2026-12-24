#pragma once

#include "dream/core/result.h"
#include "dream/online_services/online_services.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

class App;

// The project's online services module, for a game and its dedicated server (ADR 0119).
// Initialize it once, call update once a frame, then read what arrived from events():
//
//     [modules.windows]
//     online_services = ["nakama", "null"]    # Or "local", within the program, for tests.
//
//     [online_services.nakama]
//     url = "https://nakama.example.com"
//
//     m_online.find_match("duo");
//     ...
//     m_online.update();
//     for (const online_services::Event& event : m_online.events()) {
//         if (event.kind == online_services::EventKind::MatchFound) { ...join event.match... }
//     }
//
// A project that lists no online_services module has none: every request is answered with
// Failed. So are names, friends, lobbies, checks of players and bans (ADR 0122), ranked play
// (ADR 0131), data kept for players (ADR 0150), and accounts (ADR 0152), with a module that hasn't
// them, as `null`.
//
// It keeps what the events said: the player's id, name and session, their friends, and the lobby
// they are in.
//
// Players meet only players of the same version (ADR 0129): [network] version, or else the game's.
// The modes find_match, offer_server, create_lobby and find_lobbies send carry it, so matchmaking
// and lobby lists put together only one version; a lobby joined by its code that plays another is
// left, with Failed saying which. Events give modes as the game named them. A version the services
// find too old is UpdateRequired at sign-in.
class OnlineServices {
public:
    OnlineServices() = default;

    OnlineServices(const OnlineServices&) = delete;
    OnlineServices& operator=(const OnlineServices&) = delete;

    // `device_file` is the user file that keeps this device's id: a program with more than one
    // player, as a test, gives each its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::string_view device_file = "online_device.txt");
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<online_services::OnlineService> service,
               std::string_view device_file = "online_device.txt");

    // Gathers the results that arrived since the last call into events().
    void update();
    // The version this player plays.
    [[nodiscard]] const std::string& version() const noexcept {
        return m_version;
    }
    // For checks, as two builds of a game would be: before initialize, plays `version`.
    void set_version(std::string version) {
        m_version = std::move(version);
        m_version_set = true;
    }
    // After UpdateRequired: the oldest version the services take; empty until then.
    [[nodiscard]] const std::string& update_required() const noexcept {
        return m_oldest;
    }

    // What arrived at the last update.
    [[nodiscard]] std::span<const online_services::Event> events() const noexcept {
        return m_events;
    }

    // Whether there is a service behind it, as `null` and no module at all are not.
    [[nodiscard]] bool available() const {
        return m_service != nullptr && m_service->available();
    }

    // See online_services::OnlineService.
    void sign_in();
    void find_match(std::string_view mode);
    void cancel_match();
    void offer_server(const online_services::Server& server);
    void set_server_players(std::uint32_t players);

    // Whether the module has names, friends, lobbies, checks of players and bans.
    [[nodiscard]] bool social() const {
        return m_service != nullptr && m_service->social();
    }
    // Whether changes reach this player as they happen (ADR 0133).
    [[nodiscard]] bool realtime() const {
        return m_service != nullptr && m_service->realtime();
    }
    void set_name(std::string_view name);
    void set_activity(online_services::Activity activity);
    void add_friend(std::string_view name);
    void remove_friend(std::string_view player_id);
    void block(std::string_view player_id);
    void create_lobby(const online_services::LobbyDesc& desc);
    void join_lobby(std::string_view id_or_code);
    void leave_lobby();
    void find_lobbies(std::string_view mode);
    void invite(std::string_view player_id);
    void set_ready(bool ready);
    void set_lobby_data(std::string_view data);
    void send_lobby_message(std::string_view text);
    void start_lobby();
    void start_lobby_on_relay(std::string_view room, std::string_view host_key);
    // See OnlineService::request_relay_ticket: the region to host in, or the room to join.
    void request_relay_ticket(std::string_view region = {}, std::string_view room = {});
    void verify_player(std::uint32_t ticket, std::string_view token);
    void ban(std::string_view player_id, std::string_view reason, double minutes);

    // Whether the module has ranked play (ADR 0131): results, ratings, history and leaderboards.
    // Ratings are by the mode as the game names it, the same for every version of the game.
    [[nodiscard]] bool ranked() const {
        return m_service != nullptr && m_service->ranked();
    }
    void report_result(std::span<const online_services::Score> scores);
    void request_rematch(std::span<const std::string> players);
    void request_match_history(std::uint32_t count);
    void request_leaderboard(std::string_view mode, online_services::LeaderboardRange range,
                             std::uint32_t count);

    // Whether the module keeps data for each player (ADR 0150): what their game saves, and what
    // only a dedicated server gives them. `ticket` is the game's choice, and comes back with the
    // answer. No keys loads every entry.
    [[nodiscard]] bool player_data() const {
        return m_service != nullptr && m_service->player_data();
    }
    void load_data(std::uint32_t ticket = 0, std::span<const std::string> keys = {});
    void save_data(std::uint32_t ticket, std::span<const online_services::DataEntry> entries);
    // For a dedicated server.
    void load_player_data(std::uint32_t ticket, std::string_view player_id,
                          std::span<const std::string> keys = {});
    void save_player_data(std::uint32_t ticket,
                          std::span<const online_services::DataEntry> entries);

    // Whether the module can find a player again on another device, and delete one (ADR 0152).
    [[nodiscard]] bool accounts() const {
        return m_service != nullptr && m_service->accounts();
    }
    void request_accounts();
    void link_account(const player_account::Proof& proof);
    void unlink_account(std::string_view account);
    void request_recovery_code();
    // The player before is left as they were: when they can't be found again, tell the person
    // first.
    void sign_in_with(const player_account::Proof& proof);
    void sign_in_with_code(std::string_view code);
    void delete_player();

    // What the events said so far. Empty before signing in.
    [[nodiscard]] const std::string& player() const noexcept {
        return m_player;
    }
    [[nodiscard]] const std::string& name() const noexcept {
        return m_name;
    }
    // Proves to a dedicated server who this player is: send it over an encrypted connection only.
    [[nodiscard]] const std::string& token() const noexcept {
        return m_token;
    }
    [[nodiscard]] std::span<const online_services::Friend> friends() const noexcept {
        return m_friends;
    }
    [[nodiscard]] const std::optional<online_services::Lobby>& lobby() const noexcept {
        return m_lobby;
    }

    // Null without a module, or before initialize.
    [[nodiscard]] online_services::OnlineService* service() noexcept {
        return m_service.get();
    }

private:
    void unanswered(std::uint32_t ticket = 0);
    // The module, when it has the social calls; otherwise answers Failed and gives null.
    online_services::OnlineService* social_service(std::uint32_t ticket = 0);
    // The module, when it has ranked play; otherwise answers Failed and gives null.
    online_services::OnlineService* ranked_service();
    // The module, when it keeps data for players; otherwise answers Failed and gives null.
    online_services::OnlineService* data_service(std::uint32_t ticket);
    // The module, when it can find players again; otherwise answers Failed and gives null.
    online_services::OnlineService* account_service();

    std::unique_ptr<online_services::OnlineService> m_service;
    std::vector<online_services::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<online_services::Event> m_unanswered;
    std::string m_player;
    std::string m_name;
    std::string m_token;
    std::vector<online_services::Friend> m_friends;
    std::optional<online_services::Lobby> m_lobby;
    std::string m_version;
    bool m_version_set = false;
    std::string m_oldest;

    // `mode` as sent: "<mode>@<version>".
    [[nodiscard]] std::string versioned(std::string_view mode) const;
    // A mode as the game named it, and whether it is this version's.
    [[nodiscard]] std::pair<std::string, bool> unversioned(std::string_view mode) const;
};

} // namespace dream::runtime
