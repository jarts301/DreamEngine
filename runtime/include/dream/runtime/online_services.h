#pragma once

#include "dream/core/result.h"
#include "dream/online_services/online_services.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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
// Failed. So are names, friends, lobbies, checks of players and bans (ADR 0122) with a module that
// hasn't them, as `null`.
//
// It keeps what the events said: the player's id, name and session, their friends, and the lobby
// they are in.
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
    void request_relay_ticket();
    void verify_player(std::uint32_t ticket, std::string_view token);
    void ban(std::string_view player_id, std::string_view reason, double minutes);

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

    std::unique_ptr<online_services::OnlineService> m_service;
    std::vector<online_services::Event> m_events;
    // Answers given without a module, delivered at the next update as a module's would be.
    std::vector<online_services::Event> m_unanswered;
    std::string m_player;
    std::string m_name;
    std::string m_token;
    std::vector<online_services::Friend> m_friends;
    std::optional<online_services::Lobby> m_lobby;
};

} // namespace dream::runtime
