#include "dream/runtime/online_services.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/program.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <format>
#include <string>
#include <utility>

namespace dream::runtime {

using namespace online_services;

core::Result<void> OnlineServices::initialize(App& app, std::string_view device_file) {
    if (!app.has_module<OnlineService>()) {
        DREAM_LOG_INFO("The project lists no online_services module, so it plays offline only");
        return {};
    }
    core::Result<std::unique_ptr<OnlineService>> service = app.create_module<OnlineService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value(), device_file);
}

core::Result<void> OnlineServices::initialize(App& app, std::unique_ptr<OnlineService> service,
                                              std::string_view device_file) {
    if (service == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Online services need a service"};
    }
    platform::Platform& platform = app.platform();
    Context context;
    context.files = app.files().user_files();
    context.send = [&platform](const platform::HttpRequest& request) {
        return platform.post_http(request);
    };
    context.open_socket = [&platform](const platform::WebSocketRequest& request) {
        return platform.open_websocket(request);
    };
    context.device_file = std::string(device_file);
    if (!m_version_set) {
        m_version =
            std::string(app.config().get_string("network.version").value_or(game_version()));
    }
    context.version = m_version;
    if (const core::Result<void> started = service->start(context); !started.has_value()) {
        return started.error();
    }
    m_service = std::move(service);
    return {};
}

void OnlineServices::update() {
    m_events = std::move(m_unanswered);
    m_unanswered.clear();
    if (m_service != nullptr) {
        m_service->poll(m_events);
    }
    for (Event& event : m_events) {
        switch (event.kind) {
        case EventKind::LobbyChanged:
        case EventKind::Invited: {
            auto [mode, ours] = unversioned(event.lobby.mode);
            if (event.kind == EventKind::LobbyChanged && !ours && !event.lobby.mode.empty()) {
                // Joined by its code, but it plays another version: left at once.
                const std::size_t at = event.lobby.mode.rfind('@');
                std::string theirs = at == std::string::npos ? std::string("(none)")
                                                             : event.lobby.mode.substr(at + 1);
                // The lobby's owner sent it: the log takes no line breaks from them.
                std::ranges::replace_if(
                    theirs, [](char letter) { return letter < ' ' || letter > '~'; }, '?');
                DREAM_LOG_WARNING("Lobby {} plays version {}, not {}: left", event.lobby.code,
                                  theirs, m_version);
                if (m_service != nullptr) {
                    m_service->leave_lobby();
                }
                event = Event{.kind = EventKind::Failed,
                              .message = std::format("That lobby plays version {} and this game is "
                                                     "version {}",
                                                     theirs, m_version)};
                continue;
            }
            event.lobby.mode = std::move(mode);
            break;
        }
        case EventKind::LobbiesFound:
            for (LobbySummary& lobby : event.lobbies) {
                lobby.mode = unversioned(lobby.mode).first;
            }
            break;
        case EventKind::UpdateRequired:
            m_oldest = event.text;
            DREAM_LOG_WARNING("This game's version {} is too old to play online: {} or newer is "
                              "needed",
                              m_version, event.text);
            break;
        default:
            break;
        }
        switch (event.kind) {
        case EventKind::SignedIn:
            if (m_player != event.player) {
                // Another player than before (ADR 0152): what was known was the other's.
                m_friends.clear();
                m_lobby.reset();
            }
            m_player = event.player;
            m_name = event.player_name;
            m_token = event.token;
            break;
        case EventKind::NameSet:
            m_name = event.player_name;
            break;
        case EventKind::PlayerDeleted:
            m_player.clear();
            m_name.clear();
            m_token.clear();
            m_friends.clear();
            m_lobby.reset();
            break;
        case EventKind::FriendsChanged:
            m_friends = event.friends;
            break;
        case EventKind::LobbyChanged:
            m_lobby = event.lobby;
            break;
        case EventKind::LobbyLeft:
            m_lobby.reset();
            break;
        default:
            break;
        }
    }
}

std::string OnlineServices::versioned(std::string_view mode) const {
    return std::format("{}@{}", mode, m_version);
}

std::pair<std::string, bool> OnlineServices::unversioned(std::string_view mode) const {
    const std::size_t at = mode.rfind('@');
    if (at == std::string_view::npos) {
        return {std::string(mode), false};
    }
    return {std::string(mode.substr(0, at)), mode.substr(at + 1) == m_version};
}

void OnlineServices::unanswered(std::uint32_t ticket) {
    m_unanswered.push_back(Event{.kind = EventKind::Failed,
                                 .message = m_service == nullptr
                                                ? "This game has no online services"
                                                : "This game's online services have no friends, "
                                                  "lobbies or bans",
                                 .ticket = ticket});
}

OnlineService* OnlineServices::social_service(std::uint32_t ticket) {
    if (m_service != nullptr && m_service->social()) {
        return m_service.get();
    }
    unanswered(ticket);
    return nullptr;
}

void OnlineServices::set_name(std::string_view name) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->set_name(name);
    }
}

void OnlineServices::set_activity(Activity activity) {
    // Said again and again, so not answered when there is nothing to say it to.
    if (m_service != nullptr && m_service->social()) {
        m_service->set_activity(activity);
    }
}

void OnlineServices::add_friend(std::string_view name) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->add_friend(name);
    }
}

void OnlineServices::remove_friend(std::string_view player_id) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->remove_friend(player_id);
    }
}

void OnlineServices::block(std::string_view player_id) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->block(player_id);
    }
}

void OnlineServices::create_lobby(const LobbyDesc& desc) {
    if (OnlineService* service = social_service(); service != nullptr) {
        LobbyDesc versioned_desc = desc;
        versioned_desc.mode = versioned(desc.mode);
        service->create_lobby(versioned_desc);
    }
}

void OnlineServices::join_lobby(std::string_view id_or_code) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->join_lobby(id_or_code);
    }
}

void OnlineServices::leave_lobby() {
    if (m_service != nullptr && m_service->social()) {
        m_service->leave_lobby();
    }
}

void OnlineServices::find_lobbies(std::string_view mode) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->find_lobbies(versioned(mode));
    }
}

void OnlineServices::invite(std::string_view player_id) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->invite(player_id);
    }
}

void OnlineServices::set_ready(bool ready) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->set_ready(ready);
    }
}

void OnlineServices::set_lobby_data(std::string_view data) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->set_lobby_data(data);
    }
}

void OnlineServices::send_lobby_message(std::string_view text) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->send_lobby_message(text);
    }
}

void OnlineServices::start_lobby() {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->start_lobby();
    }
}

void OnlineServices::start_lobby_on_relay(std::string_view room, std::string_view host_key) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->start_lobby_on_relay(room, host_key);
    }
}

void OnlineServices::request_relay_ticket(std::string_view region, std::string_view room) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->request_relay_ticket(region, room);
    }
}

void OnlineServices::verify_player(std::uint32_t ticket, std::string_view token) {
    if (OnlineService* service = social_service(ticket); service != nullptr) {
        service->verify_player(ticket, token);
    }
}

void OnlineServices::ban(std::string_view player_id, std::string_view reason, double minutes) {
    if (OnlineService* service = social_service(); service != nullptr) {
        service->ban(player_id, reason, minutes);
    }
}

OnlineService* OnlineServices::ranked_service() {
    if (m_service != nullptr && m_service->ranked()) {
        return m_service.get();
    }
    m_unanswered.push_back(
        Event{.kind = EventKind::Failed,
              .message = m_service == nullptr ? "This game has no online services"
                                              : "This game's online services have no ranked play"});
    return nullptr;
}

void OnlineServices::report_result(std::span<const Score> scores) {
    if (OnlineService* service = ranked_service(); service != nullptr) {
        service->report_result(scores);
    }
}

void OnlineServices::request_rematch(std::span<const std::string> players) {
    if (OnlineService* service = ranked_service(); service != nullptr) {
        service->request_rematch(players);
    }
}

void OnlineServices::request_match_history(std::uint32_t count) {
    if (OnlineService* service = ranked_service(); service != nullptr) {
        service->request_match_history(count);
    }
}

void OnlineServices::request_leaderboard(std::string_view mode, LeaderboardRange range,
                                         std::uint32_t count) {
    if (OnlineService* service = ranked_service(); service != nullptr) {
        service->request_leaderboard(mode, range, count);
    }
}

OnlineService* OnlineServices::data_service(std::uint32_t ticket) {
    if (m_service != nullptr && m_service->player_data()) {
        return m_service.get();
    }
    m_unanswered.push_back(Event{.kind = EventKind::Failed,
                                 .message = m_service == nullptr
                                                ? "This game has no online services"
                                                : "This game's online services keep no data for "
                                                  "players",
                                 .ticket = ticket});
    return nullptr;
}

void OnlineServices::load_data(std::uint32_t ticket, std::span<const std::string> keys) {
    if (OnlineService* service = data_service(ticket); service != nullptr) {
        service->load_data(ticket, keys);
    }
}

void OnlineServices::save_data(std::uint32_t ticket, std::span<const DataEntry> entries) {
    if (OnlineService* service = data_service(ticket); service != nullptr) {
        service->save_data(ticket, entries);
    }
}

void OnlineServices::load_player_data(std::uint32_t ticket, std::string_view player_id,
                                      std::span<const std::string> keys) {
    if (OnlineService* service = data_service(ticket); service != nullptr) {
        service->load_player_data(ticket, player_id, keys);
    }
}

void OnlineServices::save_player_data(std::uint32_t ticket, std::span<const DataEntry> entries) {
    if (OnlineService* service = data_service(ticket); service != nullptr) {
        service->save_player_data(ticket, entries);
    }
}

OnlineService* OnlineServices::account_service() {
    if (m_service != nullptr && m_service->accounts()) {
        return m_service.get();
    }
    m_unanswered.push_back(Event{.kind = EventKind::Failed,
                                 .message = m_service == nullptr
                                                ? "This game has no online services"
                                                : "This game's online services can't find a "
                                                  "player again on another device"});
    return nullptr;
}

void OnlineServices::request_accounts() {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->request_accounts();
    }
}

void OnlineServices::link_account(const player_account::Proof& proof) {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->link_account(proof);
    }
}

void OnlineServices::unlink_account(std::string_view account) {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->unlink_account(account);
    }
}

void OnlineServices::request_recovery_code() {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->request_recovery_code();
    }
}

void OnlineServices::sign_in_with(const player_account::Proof& proof) {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->sign_in_with(proof);
    }
}

void OnlineServices::sign_in_with_code(std::string_view code) {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->sign_in_with_code(code);
    }
}

void OnlineServices::delete_player() {
    if (OnlineService* service = account_service(); service != nullptr) {
        service->delete_player();
    }
}

void OnlineServices::sign_in() {
    if (m_service != nullptr) {
        m_service->sign_in();
    } else {
        unanswered();
    }
}

void OnlineServices::find_match(std::string_view mode) {
    if (m_service != nullptr) {
        m_service->find_match(versioned(mode));
    } else {
        unanswered();
    }
}

void OnlineServices::cancel_match() {
    if (m_service != nullptr) {
        m_service->cancel_match();
    }
}

void OnlineServices::offer_server(const Server& server) {
    if (m_service != nullptr) {
        Server versioned_server = server;
        versioned_server.mode = versioned(server.mode);
        m_service->offer_server(versioned_server);
    } else {
        unanswered();
    }
}

void OnlineServices::set_server_players(std::uint32_t players) {
    if (m_service != nullptr) {
        m_service->set_server_players(players);
    }
}

} // namespace dream::runtime
