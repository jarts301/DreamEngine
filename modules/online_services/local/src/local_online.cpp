// Online services within one program (ADR 0119, 0122), for tests and a game's own checks. Signing
// in always works. Matchmaking answers at the next poll with the newest server of the mode offered
// in this program, whose players are none, or else with the one in the settings:
//
//     [online_services.local]
//     address = "127.0.0.1"
//     port = 27015
//     server_key = ""          # The server's key, when it encrypts.
//     relay_secret = ""        # Shared with the relay's [relay] secret, to sign its tickets.
//     oldest_version = ""      # Older games are UpdateRequired at sign-in (ADR 0129).
//
//     [online_services.local.relays.europe]   # Relays handed out with tickets (ADR 0130); none
//     prefix = "E"                            # by default, and the game uses its own.
//     address = "127.0.0.1"
//     port = 27100
//
// Names, friends, what players are doing, lobbies, checks of players and bans work between the
// instances in the program, as the `nakama` backend's do between programs, and arrive at the next
// poll.

#include "dream/core/config.h"
#include "dream/core/json_text.h"
#include "dream/core/module_registry.h"
#include "dream/core/sha256.h"
#include "dream/core/version.h"
#include "dream/online_services/online_services.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace online_services;

// The servers offered in this program, by any instance.
struct Offered {
    Server server;
    std::uint32_t players = 0;
    const void* owner = nullptr;
};

struct LobbyMessageEntry {
    std::uint64_t seq = 0;
    Player from;
    std::string text;
};

struct LobbyState {
    Lobby lobby;
    std::uint64_t version = 0;
    std::vector<LobbyMessageEntry> messages;
    std::uint64_t seq = 0;
    std::optional<Match> match;
    double match_at = 0.0;
};

// A lobby's match is given to its members this long; then the lobby can start another.
constexpr double k_lobby_match_seconds = 60.0;

struct PlayerState {
    std::string name;
    std::optional<Activity> activity;
    std::string lobby;
    std::map<std::string, FriendState> friends;
    std::vector<Event> invites;
    // A ban's end, in seconds of the steady clock, and why.
    double banned_until = 0.0;
    std::string ban_reason;
};

// Everything the program's instances share.
struct Shared {
    std::mutex mutex;
    std::vector<Offered> offered;
    std::map<std::string, PlayerState> players;
    std::map<std::string, std::string> tokens;
    std::map<std::string, LobbyState> lobbies;
    std::uint64_t next_lobby = 1;
};

Shared& shared() {
    static Shared state;
    return state;
}

double now_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool valid_name(std::string_view name) {
    return name.size() >= 3 && name.size() <= 16 && std::ranges::all_of(name, [](char c) {
               return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
           });
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

class LocalOnline final : public OnlineService {
public:
    LocalOnline(std::optional<Match> configured, std::string relay_secret, std::string oldest,
                std::vector<Relay> relays)
        : m_configured(std::move(configured)), m_relay_secret(std::move(relay_secret)),
          m_oldest(std::move(oldest)), m_relays(std::move(relays)) {}

    ~LocalOnline() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        std::erase_if(state.offered, [this](const Offered& entry) { return entry.owner == this; });
        if (!m_player.empty()) {
            leave(state);
            state.players[m_player].activity.reset();
        }
    }

    bool available() const override {
        return true;
    }

    core::Result<void> start(const Context& context) override {
        m_version = context.version;
        core::Result<std::string> kept = context.files.read
                                             ? context.files.read(context.device_file)
                                             : core::Result<std::string>{core::Error{
                                                   core::ErrorCode::NotFound, "no files"}};
        if (kept.has_value() && !kept.value().empty()) {
            m_device = kept.value();
        } else {
            m_device = core::random_id();
            if (context.files.write) {
                if (core::Result<void> written = context.files.write(context.device_file, m_device);
                    !written.has_value()) {
                    return written.error();
                }
            }
        }
        return {};
    }

    void sign_in() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        const bool announced = m_announced;
        if (signed_in(state) && announced) {
            m_pending.push_back(Event{.kind = EventKind::SignedIn,
                                      .player = m_player,
                                      .player_name = state.players[m_player].name,
                                      .token = token()});
        }
    }

    void find_match(std::string_view mode) override {
        {
            Shared& state = shared();
            const std::scoped_lock lock(state.mutex);
            if (!signed_in(state)) {
                return;
            }
        }
        m_searching = std::string(mode);
    }

    void cancel_match() override {
        if (m_searching.has_value()) {
            m_searching.reset();
            m_pending.push_back(Event{.kind = EventKind::Cancelled});
        }
    }

    void offer_server(const Server& server) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        std::erase_if(state.offered, [this](const Offered& entry) { return entry.owner == this; });
        state.offered.push_back(Offered{.server = server, .owner = this});
    }

    void set_server_players(std::uint32_t players) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        for (Offered& entry : state.offered) {
            if (entry.owner == this) {
                entry.players = players;
            }
        }
    }

    void poll(std::vector<Event>& events) override {
        if (m_searching.has_value()) {
            events_for_search(*m_searching);
            m_searching.reset();
        }
        {
            Shared& state = shared();
            const std::scoped_lock lock(state.mutex);
            watch(state);
        }
        for (Event& event : m_pending) {
            events.push_back(std::move(event));
        }
        m_pending.clear();
    }

    bool social() const override {
        return true;
    }

    void set_name(std::string_view name) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        if (!valid_name(name)) {
            failed("Changing the name", "A name is 3 to 16 letters, digits, '_' and '-'");
            return;
        }
        for (const auto& [id, player] : state.players) {
            if (id != m_player && lower(player.name) == lower(name)) {
                failed("Changing the name", "Someone already has that name");
                return;
            }
        }
        state.players[m_player].name = std::string(name);
        m_pending.push_back(
            Event{.kind = EventKind::NameSet, .player = m_player, .player_name = std::string(name)});
    }

    void set_activity(Activity activity) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        PlayerState& me = state.players[m_player];
        if (activity == Activity::Offline) {
            me.activity.reset();
        } else {
            me.activity = activity;
        }
    }

    void add_friend(std::string_view name) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        std::string other;
        for (const auto& [id, player] : state.players) {
            if (lower(player.name) == lower(name)) {
                other = id;
            }
        }
        if (other.empty() || other == m_player) {
            failed("Adding a friend", std::format("No other player is called {}", name));
            return;
        }
        auto& mine = state.players[m_player].friends;
        auto& theirs = state.players[other].friends;
        const auto asked = mine.find(other);
        if (asked != mine.end() && asked->second == FriendState::AskedYou) {
            mine[other] = FriendState::Friend;
            theirs[m_player] = FriendState::Friend;
        } else if (asked == mine.end() || asked->second != FriendState::Friend) {
            mine[other] = FriendState::Asked;
            if (const auto them = theirs.find(m_player);
                them == theirs.end() || them->second != FriendState::Blocked) {
                theirs[m_player] = FriendState::AskedYou;
            }
        }
        m_friends_told = false;
    }

    void remove_friend(std::string_view player_id) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        const std::string other(player_id);
        state.players[m_player].friends.erase(other);
        auto& theirs = state.players[other].friends;
        if (const auto them = theirs.find(m_player);
            them != theirs.end() && them->second != FriendState::Blocked) {
            theirs.erase(them);
        }
        m_friends_told = false;
    }

    void block(std::string_view player_id) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        const std::string other(player_id);
        if (!state.players.contains(other)) {
            failed("Blocking a player", "No such player");
            return;
        }
        state.players[m_player].friends[other] = FriendState::Blocked;
        auto& theirs = state.players[other].friends;
        if (const auto them = theirs.find(m_player);
            them != theirs.end() && them->second != FriendState::Blocked) {
            theirs.erase(them);
        }
        m_friends_told = false;
    }

    void create_lobby(const LobbyDesc& desc) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state) || banned(state, "Making a lobby")) {
            return;
        }
        if (desc.mode.empty() || desc.max_players < 2 || desc.max_players > 16) {
            failed("Making a lobby", "A lobby has a mode, and 2 to 16 players");
            return;
        }
        leave(state);
        const std::uint64_t number = state.next_lobby++;
        LobbyState lobby;
        lobby.lobby = Lobby{.id = std::format("lobby-{}", number),
                            .code = std::format("L{:04}", number % 10'000),
                            .mode = desc.mode,
                            .owner = m_player,
                            .listed = desc.listed,
                            .max_players = desc.max_players,
                            .data = desc.data};
        const std::string id = lobby.lobby.id;
        state.lobbies[id] = std::move(lobby);
        enter(state, state.lobbies[id]);
    }

    void join_lobby(std::string_view id_or_code) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state) || banned(state, "Joining the lobby")) {
            return;
        }
        LobbyState* found = nullptr;
        for (auto& [id, lobby] : state.lobbies) {
            if (id == id_or_code || lower(lobby.lobby.code) == lower(id_or_code)) {
                found = &lobby;
            }
        }
        if (found == nullptr) {
            failed("Joining the lobby", "That lobby is gone");
            return;
        }
        if (found->lobby.id == state.players[m_player].lobby) {
            m_lobby_version = 0;
            return;
        }
        if (found->match.has_value()) {
            failed("Joining the lobby", "That lobby's match has started");
            return;
        }
        if (found->lobby.members.size() >= found->lobby.max_players) {
            failed("Joining the lobby", "That lobby is full");
            return;
        }
        leave(state);
        enter(state, *found);
    }

    void leave_lobby() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (m_player.empty() || state.players[m_player].lobby.empty()) {
            return;
        }
        leave(state);
    }

    void find_lobbies(std::string_view mode) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        Event event{.kind = EventKind::LobbiesFound};
        for (const auto& [id, entry] : state.lobbies) {
            const Lobby& lobby = entry.lobby;
            if (lobby.listed && lobby.mode == mode && !entry.match.has_value() &&
                lobby.members.size() < lobby.max_players) {
                event.lobbies.push_back(LobbySummary{
                    .id = id,
                    .mode = lobby.mode,
                    .owner_name = state.players[lobby.owner].name,
                    .players = static_cast<std::uint32_t>(lobby.members.size()),
                    .max_players = lobby.max_players});
            }
        }
        m_pending.push_back(std::move(event));
    }

    void invite(std::string_view player_id) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        LobbyState* lobby = my_lobby(state, "Inviting a friend");
        if (lobby == nullptr) {
            return;
        }
        const std::string other(player_id);
        const auto& mine = state.players[m_player].friends;
        if (const auto them = mine.find(other);
            them == mine.end() || them->second != FriendState::Friend) {
            failed("Inviting a friend", "Only friends can be invited");
            return;
        }
        Event event{.kind = EventKind::Invited, .from = me(state)};
        event.lobby.id = lobby->lobby.id;
        event.lobby.code = lobby->lobby.code;
        state.players[other].invites.push_back(std::move(event));
    }

    void set_ready(bool ready) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (LobbyState* lobby = my_lobby(state, "Saying the player is ready"); lobby != nullptr) {
            for (LobbyMember& member : lobby->lobby.members) {
                if (member.player.id == m_player && member.ready != ready) {
                    member.ready = ready;
                    ++lobby->version;
                }
            }
        }
    }

    void set_lobby_data(std::string_view data) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        LobbyState* lobby = my_lobby(state, "Changing the lobby");
        if (lobby == nullptr) {
            return;
        }
        if (lobby->lobby.owner != m_player) {
            failed("Changing the lobby", "Only the lobby's owner changes its data");
            return;
        }
        lobby->lobby.data = std::string(data);
        ++lobby->version;
    }

    void send_lobby_message(std::string_view text) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        LobbyState* lobby = my_lobby(state, "Sending the message");
        if (lobby == nullptr) {
            return;
        }
        if (text.empty() || text.size() > 200) {
            failed("Sending the message", "A message is 1 to 200 characters");
            return;
        }
        lobby->messages.push_back(
            LobbyMessageEntry{.seq = ++lobby->seq, .from = me(state), .text = std::string(text)});
        if (lobby->messages.size() > 50) {
            lobby->messages.erase(lobby->messages.begin());
        }
    }

    void start_lobby() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        LobbyState* lobby = startable(state);
        if (lobby == nullptr) {
            return;
        }
        const std::optional<Match> match = free_server(state, lobby->lobby.mode);
        if (!match.has_value()) {
            failed("Starting the match", "No server is free for this lobby: try again soon");
            return;
        }
        lobby->match = match;
        lobby->match_at = now_seconds();
        ++lobby->version;
    }

    void start_lobby_on_relay(std::string_view room, std::string_view host_key) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        const bool room_ok = room.size() == 5 && std::ranges::all_of(room, [](char c) {
                                 return std::isalnum(static_cast<unsigned char>(c)) != 0;
                             });
        const bool key_ok = host_key.empty() ||
                            (host_key.size() == 64 && std::ranges::all_of(host_key, [](char c) {
                                 return std::isxdigit(static_cast<unsigned char>(c)) != 0;
                             }));
        if (!room_ok || !key_ok) {
            failed("Starting the match", "A relay room's code has 5 letters and digits");
            return;
        }
        LobbyState* lobby = startable(state);
        if (lobby == nullptr) {
            return;
        }
        std::string code(room);
        for (char& letter : code) {
            letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
        }
        lobby->match = Match{.server_key = std::string(host_key), .relay = code};
        lobby->match_at = now_seconds();
        ++lobby->version;
    }

    void request_relay_ticket(std::string_view region, std::string_view room) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (m_player.empty()) {
            failed("Getting a relay ticket", "Sign in first");
            return;
        }
        if (banned(state, "Getting a relay ticket")) {
            return;
        }
        if (m_relay_secret.empty()) {
            failed("Getting a relay ticket", "This game's online services have no relay");
            return;
        }
        // As the relay checks them (runtime/relay.h): "<player>.<expiry>.<HMAC-SHA256 in hex>".
        const auto expires = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count() +
                             k_relay_ticket_ms;
        Event answer{.kind = EventKind::RelayTicket, .player = m_player};
        if (!m_relays.empty()) {
            const Relay* const relay = pick_relay(m_relays, region, room);
            if (relay == nullptr) {
                failed("Getting a relay ticket", std::format("No relay has room {}", room));
                return;
            }
            answer.match = Match{.address = relay->address, .port = relay->port};
            answer.text = relay->region;
        }
        const std::string signed_part = std::format("{}.{}", m_player, expires);
        answer.token =
            signed_part + "." + core::hex(core::hmac_sha256(m_relay_secret, signed_part));
        m_pending.push_back(std::move(answer));
    }

    void verify_player(std::uint32_t ticket, std::string_view token) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        const auto found = state.tokens.find(std::string(token));
        if (found == state.tokens.end()) {
            failed("Checking the player", "that isn't a session", ticket);
            return;
        }
        if (const std::optional<std::string> ban = ban_of(state, found->second); ban.has_value()) {
            m_pending.push_back(Event{
                .kind = EventKind::Banned,
                .message = *ban,
                .from = Player{.id = found->second, .name = state.players[found->second].name},
                .ticket = ticket});
            return;
        }
        m_pending.push_back(Event{
            .kind = EventKind::PlayerVerified,
            .from = Player{.id = found->second, .name = state.players[found->second].name},
            .ticket = ticket});
    }

    void ban(std::string_view player_id, std::string_view reason, double minutes) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        const std::string player(player_id);
        if (!state.players.contains(player) || !std::isfinite(minutes) || minutes <= 0.0) {
            failed("Banning a player", "Give a player and the ban's minutes");
            return;
        }
        PlayerState& banned_player = state.players[player];
        banned_player.banned_until =
            std::max(banned_player.banned_until, now_seconds() + minutes * 60.0);
        banned_player.ban_reason = std::string(reason);
        m_pending.push_back(Event{.kind = EventKind::Banned, .from = Player{.id = player}});
    }

private:
    [[nodiscard]] std::string token() const {
        return "local-token-" + m_device;
    }

    // Signs in: the player's name is theirs from the start. False, with Failed, when banned.
    bool signed_in(Shared& state) {
        if (m_player.empty()) {
            m_player = "local-" + m_device.substr(0, 8);
            PlayerState& me = state.players[m_player];
            if (me.name.empty()) {
                me.name = "Player-" + m_device.substr(0, 4);
            }
            state.tokens[token()] = m_player;
        }
        if (const std::optional<std::string> ban = ban_of(state, m_player); ban.has_value()) {
            failed("Signing in", *ban);
            return false;
        }
        if (!m_oldest.empty() && !m_version.empty() &&
            core::compare_versions(m_version, m_oldest) < 0) {
            if (!m_update_told) {
                m_update_told = true;
                m_pending.push_back(Event{.kind = EventKind::UpdateRequired, .text = m_oldest});
            }
            return false;
        }
        if (!m_announced) {
            m_announced = true;
            m_pending.push_back(Event{.kind = EventKind::SignedIn,
                                      .player = m_player,
                                      .player_name = state.players[m_player].name,
                                      .token = token()});
        }
        return true;
    }

    static std::optional<std::string> ban_of(Shared& state, const std::string& player) {
        const PlayerState& entry = state.players[player];
        const double left = entry.banned_until - now_seconds();
        if (left <= 0.0) {
            return std::nullopt;
        }
        return std::format("Banned for {} more minutes: {}",
                           std::max<std::int64_t>(1, static_cast<std::int64_t>(left / 60.0 + 0.999)),
                           entry.ban_reason);
    }

    bool banned(Shared& state, std::string_view what) {
        if (const std::optional<std::string> ban = ban_of(state, m_player); ban.has_value()) {
            failed(what, *ban);
            return true;
        }
        return false;
    }

    void failed(std::string_view what, std::string_view why, std::uint32_t ticket = 0) {
        m_pending.push_back(Event{.kind = EventKind::Failed,
                                  .message = std::format("{} failed: {}", what, why),
                                  .ticket = ticket});
    }

    Player me(Shared& state) {
        return Player{.id = m_player, .name = state.players[m_player].name};
    }

    // This player's lobby, when they may start it: Failed when not.
    LobbyState* startable(Shared& state) {
        LobbyState* lobby = my_lobby(state, "Starting the match");
        if (lobby == nullptr) {
            return nullptr;
        }
        if (lobby->lobby.owner != m_player) {
            failed("Starting the match", "Only the lobby's owner starts it");
            return nullptr;
        }
        if (lobby->lobby.members.size() < 2) {
            failed("Starting the match", "A match needs two players or more");
            return nullptr;
        }
        if (!std::ranges::all_of(lobby->lobby.members,
                                 [](const LobbyMember& member) { return member.ready; })) {
            failed("Starting the match", "Everyone must be ready");
            return nullptr;
        }
        return lobby;
    }

    LobbyState* my_lobby(Shared& state, std::string_view what) {
        if (m_player.empty()) {
            failed(what, "Not in a lobby");
            return nullptr;
        }
        const auto found = state.lobbies.find(state.players[m_player].lobby);
        if (found == state.lobbies.end()) {
            failed(what, "Not in a lobby");
            return nullptr;
        }
        return &found->second;
    }

    void enter(Shared& state, LobbyState& lobby) {
        lobby.lobby.members.push_back(LobbyMember{.player = me(state)});
        ++lobby.version;
        state.players[m_player].lobby = lobby.lobby.id;
        m_lobby_version = 0;
        m_lobby_seq = lobby.seq;
        m_match_told = false;
    }

    void leave(Shared& state) {
        PlayerState& player = state.players[m_player];
        const auto found = state.lobbies.find(player.lobby);
        player.lobby.clear();
        if (found == state.lobbies.end()) {
            return;
        }
        Lobby& lobby = found->second.lobby;
        std::erase_if(lobby.members,
                      [this](const LobbyMember& member) { return member.player.id == m_player; });
        if (lobby.members.empty()) {
            state.lobbies.erase(found);
            return;
        }
        if (lobby.owner == m_player) {
            lobby.owner = lobby.members.front().player.id;
        }
        ++found->second.version;
    }

    std::optional<Match> free_server(Shared& state, const std::string& mode) {
        for (auto entry = state.offered.rbegin(); entry != state.offered.rend(); ++entry) {
            if (entry->server.mode == mode && entry->players == 0) {
                return Match{.address = entry->server.address,
                             .port = entry->server.port,
                             .server_key = entry->server.server_key};
            }
        }
        return m_configured;
    }

    // What changed for this player since the last poll: friends, invites and their lobby.
    void watch(Shared& state) {
        if (m_player.empty()) {
            return;
        }
        PlayerState& me = state.players[m_player];
        if (me.activity.has_value()) {
            std::vector<Friend> friends;
            for (const auto& [id, relation] : me.friends) {
                const PlayerState& other = state.players[id];
                Friend entry{.player = Player{.id = id, .name = other.name}, .state = relation};
                if (relation == FriendState::Friend && other.activity.has_value()) {
                    entry.activity = other.lobby.empty() ? *other.activity : Activity::InLobby;
                    entry.lobby = other.lobby;
                }
                friends.push_back(std::move(entry));
            }
            std::ranges::sort(friends, {}, [](const Friend& f) { return f.player.name; });
            for (const Friend& entry : friends) {
                const bool known = std::ranges::any_of(m_friends, [&entry](const Friend& before) {
                    return before.player.id == entry.player.id &&
                           before.state == FriendState::AskedYou;
                });
                if (entry.state == FriendState::AskedYou && !known) {
                    m_pending.push_back(Event{.kind = EventKind::FriendAsked, .from = entry.player});
                }
            }
            if (!m_friends_told || friends != m_friends) {
                m_friends = friends;
                m_friends_told = true;
                m_pending.push_back(Event{.kind = EventKind::FriendsChanged, .friends = friends});
            }
            for (Event& invite : me.invites) {
                m_pending.push_back(std::move(invite));
            }
            me.invites.clear();
        }
        const auto found = state.lobbies.find(me.lobby);
        if (found == state.lobbies.end()) {
            if (m_in_lobby) {
                m_in_lobby = false;
                m_pending.push_back(Event{.kind = EventKind::LobbyLeft,
                                          .message = me.lobby.empty() ? "You left the lobby"
                                                                      : "The lobby closed"});
            }
            return;
        }
        LobbyState& lobby = found->second;
        if (lobby.match.has_value() && now_seconds() - lobby.match_at > k_lobby_match_seconds) {
            lobby.match.reset();
            for (LobbyMember& member : lobby.lobby.members) {
                member.ready = false;
            }
            ++lobby.version;
        }
        if (!m_in_lobby || lobby.version != m_lobby_version) {
            m_in_lobby = true;
            m_lobby_version = lobby.version;
            m_pending.push_back(Event{.kind = EventKind::LobbyChanged, .lobby = lobby.lobby});
        }
        for (const LobbyMessageEntry& message : lobby.messages) {
            if (message.seq > m_lobby_seq) {
                m_lobby_seq = message.seq;
                m_pending.push_back(Event{
                    .kind = EventKind::LobbyMessage, .from = message.from, .text = message.text});
            }
        }
        if (!lobby.match.has_value()) {
            m_match_told = false;
        } else if (!m_match_told) {
            m_match_told = true;
            m_pending.push_back(
                Event{.kind = EventKind::MatchFound, .player = m_player, .match = *lobby.match});
        }
    }

    void events_for_search(const std::string& mode) {
        std::optional<Match> found;
        {
            Shared& state = shared();
            const std::scoped_lock lock(state.mutex);
            for (auto entry = state.offered.rbegin(); entry != state.offered.rend(); ++entry) {
                if (entry->server.mode == mode) {
                    found = Match{.address = entry->server.address,
                                  .port = entry->server.port,
                                  .server_key = entry->server.server_key};
                    break;
                }
            }
        }
        if (!found.has_value()) {
            found = m_configured;
        }
        if (!found.has_value()) {
            m_pending.push_back(Event{.kind = EventKind::Failed,
                                      .message = std::format("No server plays '{}'", mode)});
            return;
        }
        m_pending.push_back(
            Event{.kind = EventKind::MatchFound, .player = m_player, .match = *found});
    }

    static constexpr std::int64_t k_relay_ticket_ms = 120'000;

    std::optional<Match> m_configured;
    std::string m_relay_secret;
    std::string m_oldest;
    std::vector<Relay> m_relays;
    std::string m_version;
    bool m_update_told = false;
    std::string m_device;
    std::string m_player;
    bool m_announced = false;
    std::optional<std::string> m_searching;
    std::vector<Event> m_pending;
    std::vector<Friend> m_friends;
    bool m_friends_told = false;
    bool m_in_lobby = false;
    std::uint64_t m_lobby_version = 0;
    std::uint64_t m_lobby_seq = 0;
    bool m_match_told = false;
};

core::Result<std::unique_ptr<OnlineService>> create(const core::Config& config) {
    std::optional<Match> configured;
    if (const std::optional<std::string_view> address =
            config.get_string("online_services.local.address");
        address.has_value()) {
        const std::int64_t port = config.get_int("online_services.local.port").value_or(0);
        if (port <= 0 || port > 65535) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'online_services.local.port' must be from 1 to 65535"};
        }
        configured = Match{
            .address = std::string(*address),
            .port = static_cast<std::uint16_t>(port),
            .server_key =
                std::string(config.get_string("online_services.local.server_key").value_or("")),
        };
    }
    std::vector<Relay> relays;
    for (const std::string_view region : config.tables_in("online_services.local.relays")) {
        const std::string table = std::format("online_services.local.relays.{}", region);
        const std::int64_t port = config.get_int(table + ".port").value_or(0);
        const std::optional<std::string_view> address = config.get_string(table + ".address");
        if (!address.has_value() || address->empty() || port <= 0 || port > 65535) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("[{}] needs an address and a port from 1 to 65535", table)};
        }
        relays.push_back(Relay{
            .region = std::string(region),
            .prefix = std::string(config.get_string(table + ".prefix").value_or("")),
            .address = std::string(*address),
            .port = static_cast<std::uint16_t>(port),
        });
    }
    return std::unique_ptr<OnlineService>{std::make_unique<LocalOnline>(
        std::move(configured),
        std::string(config.get_string("online_services.local.relay_secret").value_or("")),
        std::string(config.get_string("online_services.local.oldest_version").value_or("")),
        std::move(relays))};
}

} // namespace

[[nodiscard]] core::Result<void> register_online_services_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<OnlineService>{.name = "local", .create = &create});
}

} // namespace dream::modules
