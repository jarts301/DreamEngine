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
//     ranked_modes = []        # Modes matched by skill rating (ADR 0131), as the game names them.
//     rating_gap = 100         # How far apart two ranked players' ratings may be at first,
//     rating_gap_per_second = 25   # and how much more for each second they wait.
//
//     [online_services.local.relays.europe]   # Relays handed out with tickets (ADR 0130); none
//     prefix = "E"                            # by default, and the game uses its own.
//     address = "127.0.0.1"
//     port = 27100
//
// Names, friends, what players are doing, lobbies, checks of players and bans work between the
// instances in the program, as the `nakama` backend's do between programs, and arrive at the next
// poll. So does ranked play: a ranked mode's players wait until another of a close rating waits
// too and a server of the mode is free, as with Nakama, and its server reports the result. What a
// game keeps for each player (ADR 0150) lasts as long as the program, and so do the store accounts
// and recovery codes that find a player again (ADR 0152), which are taken without any check.

#include "dream/core/config.h"
#include "dream/core/json_text.h"
#include "dream/core/module_registry.h"
#include "dream/core/sha256.h"
#include "dream/core/version.h"
#include "dream/online_services/online_services.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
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
    // Handed out to ranked players, who are on their way.
    double reserved_until = 0.0;
};

// A ranked player waiting for a match (ADR 0131).
struct Waiting {
    std::string mode;
    double since = 0.0;
    double rating = 0.0;
};

// A ranked match matchmaking made, which its server may report once.
struct RankedMatch {
    // As the game names it, without its version.
    std::string mode;
    std::string server;
    // Sorted.
    std::vector<std::string> players;
    double at = 0.0;
    bool reported = false;
    bool rematched = false;
};

// A ranked match is reported within this long of being made, and a server's players get there
// within this long of it being handed out.
constexpr double k_ranked_match_seconds = 3.0 * 60.0 * 60.0;
constexpr double k_reserved_seconds = 30.0;
constexpr std::size_t k_most_history = 20;
constexpr std::uint32_t k_most_leaderboard = 50;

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
    // Finding them again (ADR 0152): store accounts by name, each with what proved it, and their
    // recovery code's letters.
    std::map<std::string, std::string> accounts;
    std::string code;
};

// Everything the program's instances share.
struct Shared {
    std::mutex mutex;
    std::vector<Offered> offered;
    std::map<std::string, PlayerState> players;
    std::map<std::string, std::string> tokens;
    // Whose a device is, once it was made another player's than its own (ADR 0152).
    std::map<std::string, std::string> devices;
    std::map<std::string, LobbyState> lobbies;
    std::uint64_t next_lobby = 1;
    std::map<std::string, Waiting> waiting;
    std::map<std::string, Match> assigned;
    std::vector<RankedMatch> matches;
    // By mode, then player.
    std::map<std::string, std::map<std::string, Rating>> ratings;
    // The newest first.
    std::map<std::string, std::vector<PastMatch>> history;
    // What the game keeps for each player (ADR 0150), by the player, then the kind and key.
    std::map<std::string, std::map<std::pair<DataKind, std::string>, DataEntry>> data;
    std::uint64_t next_data_version = 1;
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

// A mode without the version the runtime adds (ADR 0129).
std::string base_mode(std::string_view mode) {
    return std::string(mode.substr(0, mode.rfind('@')));
}

std::int64_t unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// The part of a leaderboard `range` asks for: ranked by rating, the best first, and the same
// ratings by player id.
std::vector<LeaderboardEntry> leaderboard_part(std::vector<LeaderboardEntry> board,
                                               const std::string& me, LeaderboardRange range,
                                               std::uint32_t count) {
    std::ranges::stable_sort(board, std::ranges::greater{},
                             [](const LeaderboardEntry& entry) { return entry.rating.value; });
    for (std::size_t i = 0; i < board.size(); ++i) {
        board[i].rank = static_cast<std::uint32_t>(i + 1);
    }
    const std::size_t most = std::clamp<std::uint32_t>(count, 1, k_most_leaderboard);
    std::size_t first = 0;
    if (range == LeaderboardRange::AroundMe) {
        const auto mine = std::ranges::find(
            board, me, [](const LeaderboardEntry& entry) { return entry.player.id; });
        if (mine == board.end()) {
            return {};
        }
        const auto at = static_cast<std::size_t>(mine - board.begin());
        first = at > most / 2 ? at - most / 2 : 0;
        first = std::min(first, board.size() > most ? board.size() - most : 0);
    }
    const std::size_t last = std::min(board.size(), first + most);
    return {board.begin() + static_cast<std::ptrdiff_t>(first),
            board.begin() + static_cast<std::ptrdiff_t>(last)};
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
                std::vector<Relay> relays, std::vector<std::string> ranked_modes, RatingGap gap)
        : m_configured(std::move(configured)), m_relay_secret(std::move(relay_secret)),
          m_oldest(std::move(oldest)), m_relays(std::move(relays)),
          m_ranked_modes(std::move(ranked_modes)), m_gap(gap) {}

    ~LocalOnline() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        std::erase_if(state.offered, [this](const Offered& entry) { return entry.owner == this; });
        if (!m_player.empty() && state.players.contains(m_player)) {
            leave(state);
            state.players[m_player].activity.reset();
            state.waiting.erase(m_player);
        }
    }

    bool available() const override {
        return true;
    }

    core::Result<void> start(const Context& context) override {
        m_version = context.version;
        m_files = context.files;
        m_device_file = context.device_file;
        core::Result<std::string> kept = context.files.read
                                             ? context.files.read(context.device_file)
                                             : core::Result<std::string>{core::Error{
                                                   core::ErrorCode::NotFound, "no files"}};
        if (kept.has_value() && !kept.value().empty()) {
            m_device = kept.value();
        } else if (!kept.has_value() && kept.error().code != core::ErrorCode::NotFound) {
            return kept.error();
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
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        if (is_ranked(mode)) {
            // Waits for another player of a close rating, and a free server (ADR 0131).
            const std::string base = base_mode(mode);
            const auto rating = state.ratings[base].find(m_player);
            state.assigned.erase(m_player);
            state.waiting[m_player] =
                Waiting{.mode = std::string(mode),
                        .since = now_seconds(),
                        .rating = rating == state.ratings[base].end() ? Rating{}.value
                                                                      : rating->second.value};
            m_ranked_search = true;
            return;
        }
        m_searching = std::string(mode);
    }

    void cancel_match() override {
        if (m_ranked_search) {
            Shared& state = shared();
            const std::scoped_lock lock(state.mutex);
            state.waiting.erase(m_player);
            state.assigned.erase(m_player);
            m_ranked_search = false;
            m_pending.push_back(Event{.kind = EventKind::Cancelled});
            return;
        }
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
                // Its players came: the hold for them ends.
                if (players > 0) {
                    entry.reserved_until = 0.0;
                }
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
            if (m_ranked_search) {
                pair(state);
                if (const auto found = state.assigned.find(m_player);
                    found != state.assigned.end()) {
                    m_pending.push_back(Event{
                        .kind = EventKind::MatchFound, .player = m_player, .match = found->second});
                    state.assigned.erase(found);
                    m_ranked_search = false;
                }
            }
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
        // Said again and again, so it doesn't make the next player after one is deleted.
        if (m_signed_out || !signed_in(state)) {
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
        if (const auto player = state.players.find(other); player != state.players.end()) {
            auto& theirs = player->second.friends;
            if (const auto them = theirs.find(m_player);
                them != theirs.end() && them->second != FriendState::Blocked) {
                theirs.erase(them);
            }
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
        if (const auto player = state.players.find(other); player != state.players.end()) {
            auto& theirs = player->second.friends;
            if (const auto them = theirs.find(m_player);
                them != theirs.end() && them->second != FriendState::Blocked) {
                theirs.erase(them);
            }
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

    bool ranked() const override {
        return true;
    }

    void report_result(std::span<const Score> scores) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        const std::optional<std::string> server = my_server(state, "Reporting the result");
        if (!server.has_value()) {
            return;
        }
        std::vector<std::string> players;
        for (const Score& score : scores) {
            players.push_back(score.player);
        }
        std::ranges::sort(players);
        RankedMatch* match = nullptr;
        for (RankedMatch& made : state.matches) {
            if (made.server == *server && !made.reported && made.players == players &&
                now_seconds() - made.at < k_ranked_match_seconds) {
                match = &made;
            }
        }
        if (match == nullptr) {
            failed("Reporting the result",
                   "No ranked match on this server is waiting for these players' result");
            return;
        }
        match->reported = true;
        match->at = now_seconds();
        std::map<std::string, Rating>& ratings = state.ratings[match->mode];
        std::vector<Rating> before;
        std::vector<std::int32_t> points;
        for (const Score& score : scores) {
            before.push_back(ratings[score.player]);
            points.push_back(score.score);
        }
        const std::vector<Rating> after = rate_match(before, points);
        Event event{.kind = EventKind::ResultRecorded, .text = match->mode};
        for (std::size_t i = 0; i < scores.size(); ++i) {
            // Someone deleted since isn't put back among them (ADR 0152).
            if (state.players.contains(scores[i].player)) {
                ratings[scores[i].player] = after[i];
            } else {
                ratings.erase(scores[i].player);
            }
            event.results.push_back(PlayerResult{
                .player = Player{.id = scores[i].player, .name = name_of(state, scores[i].player)},
                .score = scores[i].score,
                .before = before[i],
                .after = after[i]});
        }
        const PastMatch past{.mode = match->mode, .ended_ms = unix_ms(), .players = event.results};
        for (const Score& score : scores) {
            if (!state.players.contains(score.player)) {
                continue;
            }
            std::vector<PastMatch>& history = state.history[score.player];
            history.insert(history.begin(), past);
            if (history.size() > k_most_history) {
                history.resize(k_most_history);
            }
        }
        m_pending.push_back(std::move(event));
    }

    void request_rematch(std::span<const std::string> players) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        const std::optional<std::string> server = my_server(state, "Making a rematch");
        if (!server.has_value()) {
            return;
        }
        std::vector<std::string> sorted(players.begin(), players.end());
        std::ranges::sort(sorted);
        RankedMatch* last = nullptr;
        for (RankedMatch& made : state.matches) {
            if (made.server == *server && made.reported && !made.rematched &&
                made.players == sorted && now_seconds() - made.at < k_ranked_match_seconds) {
                last = &made;
            }
        }
        if (last == nullptr) {
            failed("Making a rematch",
                   "These players' last ranked match here hasn't been reported");
            return;
        }
        last->rematched = true;
        const std::string mode = last->mode;
        state.matches.push_back(
            RankedMatch{.mode = mode, .server = *server, .players = sorted, .at = now_seconds()});
        m_pending.push_back(Event{.kind = EventKind::RematchReady, .text = mode});
    }

    void request_match_history(std::uint32_t count) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        Event event{.kind = EventKind::MatchHistory};
        const std::vector<PastMatch>& history = state.history[m_player];
        const std::size_t most =
            std::min<std::size_t>(std::clamp<std::uint32_t>(count, 1, 20), history.size());
        event.history.assign(history.begin(), history.begin() + static_cast<std::ptrdiff_t>(most));
        for (PastMatch& past : event.history) {
            for (PlayerResult& result : past.players) {
                result.player.name = name_of(state, result.player.id);
            }
        }
        m_pending.push_back(std::move(event));
    }

    void request_leaderboard(std::string_view mode, LeaderboardRange range,
                             std::uint32_t count) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        std::vector<LeaderboardEntry> board;
        for (const auto& [id, rating] : state.ratings[base_mode(mode)]) {
            if (rating.matches > 0) {
                board.push_back(LeaderboardEntry{
                    .player = Player{.id = id, .name = state.players[id].name}, .rating = rating});
            }
        }
        m_pending.push_back(
            Event{.kind = EventKind::LeaderboardFound,
                  .text = base_mode(mode),
                  .leaderboard = leaderboard_part(std::move(board), m_player, range, count)});
    }

    bool player_data() const override {
        return true;
    }

    void load_data(std::uint32_t ticket, std::span<const std::string> keys) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (signed_in(state)) {
            load_entries(state, ticket, m_player, keys);
        } else {
            failed("Loading a player's data", "the player isn't signed in", ticket);
        }
    }

    void save_data(std::uint32_t ticket, std::span<const DataEntry> entries) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            failed("Saving a player's data", "the player isn't signed in", ticket);
            return;
        }
        std::vector<DataEntry> mine(entries.begin(), entries.end());
        for (DataEntry& entry : mine) {
            entry.player = m_player;
        }
        save_entries(state, ticket, mine, false);
    }

    void load_player_data(std::uint32_t ticket, std::string_view player_id,
                          std::span<const std::string> keys) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        load_entries(state, ticket, std::string(player_id), keys);
    }

    void save_player_data(std::uint32_t ticket, std::span<const DataEntry> entries) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        save_entries(state, ticket, entries, true);
    }

    bool accounts() const override {
        return true;
    }

    void request_accounts() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        const PlayerState& me = state.players[m_player];
        Event event{.kind = EventKind::AccountsFound, .player = m_player};
        event.accounts.recovery_code = !me.code.empty();
        for (const auto& [account, proof] : me.accounts) {
            event.accounts.accounts.push_back(account);
        }
        m_pending.push_back(std::move(event));
    }

    void link_account(const player_account::Proof& proof) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        if (!usable(proof)) {
            failed("Linking the account", "the account's proof is empty");
            return;
        }
        const std::string text = proof_text(proof);
        for (const auto& [id, player] : state.players) {
            const auto theirs = player.accounts.find(proof.account);
            if (id != m_player && theirs != player.accounts.end() && theirs->second == text) {
                m_pending.push_back(Event{.kind = EventKind::AccountInUse, .text = proof.account});
                return;
            }
        }
        state.players[m_player].accounts[proof.account] = text;
        m_pending.push_back(Event{.kind = EventKind::AccountLinked, .text = proof.account});
    }

    void unlink_account(std::string_view account) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        state.players[m_player].accounts.erase(std::string(account));
        m_pending.push_back(
            Event{.kind = EventKind::AccountUnlinked, .text = std::string(account)});
    }

    void request_recovery_code() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!signed_in(state)) {
            return;
        }
        // Four groups of four, as the Nakama module's.
        const std::string letters = code_letters(core::random_id()).substr(0, 16);
        state.players[m_player].code = letters;
        std::string shown = letters;
        for (const std::size_t at : {12U, 8U, 4U}) {
            shown.insert(at, "-");
        }
        m_pending.push_back(Event{.kind = EventKind::RecoveryCode, .text = shown});
    }

    void sign_in_with(const player_account::Proof& proof) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        if (!usable(proof)) {
            failed(k_switching, "the account's proof is empty");
            return;
        }
        switch_player(state, proof.account,
                      [&proof, text = proof_text(proof)](const PlayerState& player) {
                          const auto theirs = player.accounts.find(proof.account);
                          return theirs != player.accounts.end() && theirs->second == text;
                      });
    }

    void sign_in_with_code(std::string_view code) override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        switch_player(state, "", [letters = code_letters(code)](const PlayerState& player) {
            return !letters.empty() && player.code == letters;
        });
    }

    void delete_player() override {
        Shared& state = shared();
        const std::scoped_lock lock(state.mutex);
        std::string player = m_player;
        if (player.empty()) {
            const auto theirs = state.devices.find(m_device);
            player =
                theirs != state.devices.end() ? theirs->second : "local-" + m_device.substr(0, 8);
        }
        if (!new_device("Deleting the player")) {
            return;
        }
        forget_player(state);
        state.players.erase(player);
        for (auto& [id, other] : state.players) {
            other.friends.erase(player);
        }
        state.data.erase(player);
        state.history.erase(player);
        for (auto& [mode, ratings] : state.ratings) {
            ratings.erase(player);
        }
        std::erase_if(state.tokens,
                      [&player](const auto& entry) { return entry.second == player; });
        std::erase_if(state.devices,
                      [&player](const auto& entry) { return entry.second == player; });
        m_signed_out = true;
        m_pending.push_back(Event{.kind = EventKind::PlayerDeleted});
    }

private:
    void load_entries(Shared& state, std::uint32_t ticket, const std::string& player,
                      std::span<const std::string> keys) {
        Event event{.kind = EventKind::DataLoaded, .from = Player{.id = player}, .ticket = ticket};
        for (const auto& [id, entry] : state.data[player]) {
            if (keys.empty() || std::ranges::find(keys, id.second) != keys.end()) {
                event.data.push_back(entry);
            }
        }
        m_pending.push_back(std::move(event));
    }

    // All of them, or none when one isn't the copy there is now.
    void save_entries(Shared& state, std::uint32_t ticket, std::span<const DataEntry> entries,
                      bool as_server) {
        constexpr std::string_view what = "Saving a player's data";
        if (const std::string_view problem = data_problem(entries, as_server); !problem.empty()) {
            failed(what, problem, ticket);
            return;
        }
        Event event{.kind = EventKind::DataSaved,
                    .from = Player{.id = entries.front().player},
                    .ticket = ticket};
        std::map<std::string, std::size_t> added;
        for (const DataEntry& entry : entries) {
            if (!state.players.contains(entry.player)) {
                failed(what, "there is no such player", ticket);
                return;
            }
            auto& kept = state.data[entry.player];
            const auto now = kept.find({entry.kind, entry.key});
            if ((now == kept.end() ? std::string() : now->second.version) != entry.version) {
                event.kind = EventKind::DataConflict;
                event.data.push_back(
                    now != kept.end()
                        ? now->second
                        : DataEntry{.player = entry.player, .kind = entry.kind, .key = entry.key});
            }
            added[entry.player] += now == kept.end() && !entry.value.empty() ? 1 : 0;
        }
        if (event.kind == EventKind::DataConflict) {
            m_pending.push_back(std::move(event));
            return;
        }
        for (const auto& [player, more] : added) {
            const auto of_kind = std::ranges::count_if(state.data[player], [&](const auto& kept) {
                return kept.first.first == entries.front().kind;
            });
            if (more > 0 && static_cast<std::size_t>(of_kind) + more > k_most_data_entries) {
                failed(what, "A player has 32 entries of each kind at most", ticket);
                return;
            }
        }
        for (DataEntry entry : entries) {
            auto& kept = state.data[entry.player];
            if (entry.value.empty()) {
                kept.erase({entry.kind, entry.key});
                entry.version.clear();
            } else {
                entry.version = std::to_string(state.next_data_version++);
                kept[{entry.kind, entry.key}] = entry;
            }
            event.data.push_back(std::move(entry));
        }
        m_pending.push_back(std::move(event));
    }

    [[nodiscard]] bool is_ranked(std::string_view mode) const {
        return std::ranges::find(m_ranked_modes, base_mode(mode)) != m_ranked_modes.end();
    }

    // The id of the server this instance offered: only it reports results.
    std::optional<std::string> my_server(Shared& state, std::string_view what) {
        for (const Offered& entry : state.offered) {
            if (entry.owner == this) {
                return entry.server.id;
            }
        }
        failed(what, "Only a dedicated server that offered itself reports ranked matches");
        return std::nullopt;
    }

    // Pairs waiting ranked players, the longest waiting first, each with the longest waiting one
    // close enough to their rating, on a free server of their mode.
    void pair(Shared& state) {
        const double now = now_seconds();
        std::vector<std::pair<std::string, Waiting>> queue(state.waiting.begin(),
                                                           state.waiting.end());
        std::ranges::sort(queue, {}, [](const auto& entry) { return entry.second.since; });
        std::vector<bool> taken(queue.size(), false);
        for (std::size_t i = 0; i < queue.size(); ++i) {
            for (std::size_t j = i + 1; j < queue.size() && !taken[i]; ++j) {
                const Waiting& a = queue[i].second;
                const Waiting& b = queue[j].second;
                if (taken[j] || a.mode != b.mode ||
                    !close_enough(m_gap, a.rating, now - a.since, b.rating, now - b.since)) {
                    continue;
                }
                Offered* server = nullptr;
                for (auto entry = state.offered.rbegin(); entry != state.offered.rend(); ++entry) {
                    if (entry->server.mode == a.mode && entry->players == 0 &&
                        entry->reserved_until < now) {
                        server = &*entry;
                        break;
                    }
                }
                if (server == nullptr) {
                    return;
                }
                server->reserved_until = now + k_reserved_seconds;
                const Match match{.address = server->server.address,
                                  .port = server->server.port,
                                  .server_key = server->server.server_key};
                std::vector<std::string> players{queue[i].first, queue[j].first};
                std::ranges::sort(players);
                for (const std::string& player : players) {
                    state.waiting.erase(player);
                    state.assigned[player] = match;
                }
                state.matches.push_back(RankedMatch{.mode = base_mode(a.mode),
                                                    .server = server->server.id,
                                                    .players = std::move(players),
                                                    .at = now});
                taken[i] = taken[j] = true;
            }
        }
        std::erase_if(state.matches, [now](const RankedMatch& match) {
            return now - match.at > k_ranked_match_seconds;
        });
    }

    [[nodiscard]] std::string token() const {
        return "local-token-" + m_device;
    }

    static constexpr std::string_view k_switching = "Signing in as another player";

    // Another id for this device, kept in place of the one before. False, with Failed, when it
    // can't be.
    bool new_device(std::string_view what) {
        const std::string next = core::random_id();
        if (m_files.write) {
            if (const core::Result<void> written = m_files.write(m_device_file, next);
                !written.has_value()) {
                failed(what, written.error().message);
                return false;
            }
        }
        m_device = next;
        return true;
    }

    // Nothing known of the player before is the next one's: their lobby, search and friends.
    void forget_player(Shared& state) {
        if (state.players.contains(m_player)) {
            leave(state);
            state.players[m_player].activity.reset();
        }
        state.waiting.erase(m_player);
        state.assigned.erase(m_player);
        if (m_searching.has_value() || m_ranked_search) {
            m_searching.reset();
            m_ranked_search = false;
            m_pending.push_back(Event{.kind = EventKind::Cancelled});
        }
        if (m_in_lobby) {
            m_in_lobby = false;
            m_pending.push_back(
                Event{.kind = EventKind::LobbyLeft, .message = "The player changed"});
        }
        m_player.clear();
        m_announced = false;
        m_friends.clear();
        m_friends_told = false;
    }

    // Makes this device's player the one `is_theirs` finds. NoSuchPlayer names `account`.
    template <typename IsTheirs>
    void switch_player(Shared& state, const std::string& account, const IsTheirs& is_theirs) {
        const auto found = std::ranges::find_if(
            state.players, [&is_theirs](const auto& entry) { return is_theirs(entry.second); });
        if (found == state.players.end()) {
            m_pending.push_back(Event{.kind = EventKind::NoSuchPlayer, .text = account});
            return;
        }
        const std::string player = found->first;
        if (const std::optional<std::string> ban = ban_of(state, player); ban.has_value()) {
            failed(k_switching, *ban);
            return;
        }
        if (player != m_player) {
            if (!new_device(k_switching)) {
                return;
            }
            forget_player(state);
            state.devices[m_device] = player;
        }
        const bool announced = m_announced;
        if (signed_in(state) && announced) {
            announce(state);
        }
    }

    void announce(Shared& state) {
        m_announced = true;
        m_pending.push_back(Event{.kind = EventKind::SignedIn,
                                  .player = m_player,
                                  .player_name = state.players[m_player].name,
                                  .token = token()});
    }

    // A code as typed: with any spaces, dashes and small letters.
    static std::string code_letters(std::string_view code) {
        std::string letters;
        for (const char c : code) {
            if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
                letters += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
        }
        return letters;
    }

    // A player's name; one who was deleted has the one they began with, as nothing else is kept.
    static std::string name_of(const Shared& state, const std::string& player) {
        const auto found = state.players.find(player);
        return found != state.players.end()
                   ? found->second.name
                   : "Player-" +
                         player.substr(std::min<std::size_t>(std::string_view("local-").size(),
                                                             player.size()),
                                       4);
    }

    // What tells one store account from another: here, all of its proof.
    static std::string proof_text(const player_account::Proof& proof) {
        std::string text = proof.token;
        for (const auto& [name, value] : proof.details) {
            text += std::format("\n{}={}", name, value);
        }
        return text;
    }

    static bool usable(const player_account::Proof& proof) {
        return !proof.account.empty() && (!proof.token.empty() || !proof.details.empty());
    }

    // Signs in: the player's name is theirs from the start. False, with Failed, when banned.
    bool signed_in(Shared& state) {
        m_signed_out = false;
        if (!m_player.empty() && !state.players.contains(m_player)) {
            forget_player(state); // Deleted from another device: this is someone new.
        }
        if (m_player.empty()) {
            const auto theirs = state.devices.find(m_device);
            m_player =
                theirs != state.devices.end() ? theirs->second : "local-" + m_device.substr(0, 8);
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
            announce(state);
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
        end_old_match(*lobby);
        if (lobby->match.has_value()) {
            failed("Starting the match", "The lobby's match has started");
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

    // A match given long enough is over: the lobby may start another once everyone is ready again.
    static void end_old_match(LobbyState& lobby) {
        if (!lobby.match.has_value() || now_seconds() - lobby.match_at <= k_lobby_match_seconds) {
            return;
        }
        lobby.match.reset();
        for (LobbyMember& member : lobby.lobby.members) {
            member.ready = false;
        }
        ++lobby.version;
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
        if (m_player.empty() || !state.players.contains(m_player)) {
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
        end_old_match(lobby);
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
    std::vector<std::string> m_ranked_modes;
    RatingGap m_gap;
    bool m_ranked_search = false;
    std::string m_version;
    bool m_update_told = false;
    core::UserFiles m_files;
    std::string m_device_file;
    std::string m_device;
    std::string m_player;
    bool m_announced = false;
    // After deleting the player: nothing makes a new one until the game asks for something.
    bool m_signed_out = false;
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
    std::vector<std::string> ranked_modes;
    if (const auto modes = config.get_string_list("online_services.local.ranked_modes");
        modes.has_value()) {
        ranked_modes.assign(modes->begin(), modes->end());
    }
    const RatingGap gap{
        .start = config.get_float("online_services.local.rating_gap").value_or(RatingGap{}.start),
        .per_second = config.get_float("online_services.local.rating_gap_per_second")
                          .value_or(RatingGap{}.per_second)};
    if (!(gap.start >= 0.0) || !(gap.per_second >= 0.0)) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Settings 'online_services.local.rating_gap' and "
                           "'rating_gap_per_second' must be 0 or more"};
    }
    return std::unique_ptr<OnlineService>{std::make_unique<LocalOnline>(
        std::move(configured),
        std::string(config.get_string("online_services.local.relay_secret").value_or("")),
        std::string(config.get_string("online_services.local.oldest_version").value_or("")),
        std::move(relays), std::move(ranked_modes), gap)};
}

} // namespace

[[nodiscard]] core::Result<void> register_online_services_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<OnlineService>{.name = "local", .create = &create});
}

} // namespace dream::modules
