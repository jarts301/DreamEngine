#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"
#include "dream/online_services/player_data.h"
#include "dream/online_services/ratings.h"
#include "dream/platform/platform.h"
#include "dream/player_account/player_account.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::online_services {

// Online services: signing a player in, and matchmaking that hands out a dedicated server to play
// on (ADR 0119); names, friends and what they are doing, lobbies that start a match together, and
// a dedicated server's checks of who its players are, and bans (ADR 0122); and ranked play: results
// that dedicated servers report, skill ratings that matchmaking pairs by, match history and
// leaderboards (ADR 0131); what a game keeps for each player (ADR 0150); and finding a player again
// on another device (ADR 0152). As with the store's services (ADR 0094), nothing waits: a game
// starts requests, and the results arrive as events, gathered once a frame by poll.
//
// A dedicated server takes part too: it offers itself to matchmaking, and says how many play on
// it, so a busy server isn't handed out. The engine's backends are `nakama`, for Nakama servers,
// `local`, which matches within the program, for tests, and `null`, which has no services.

// Sends one request and gives the answer, from any thread. The runtime sends through the platform.
using Sender = std::function<core::Result<platform::HttpResponse>(const platform::HttpRequest&)>;
// Opens a WebSocket (ADR 0133), from any thread. The runtime opens it through the platform.
using SocketOpener = std::function<core::Result<std::unique_ptr<platform::WebSocket>>(
    const platform::WebSocketRequest&)>;

struct Context {
    // The game's user folder, for what a backend keeps between runs, such as the device's id.
    core::UserFiles files;
    Sender send;
    // For a backend whose changes reach players as they happen (ADR 0133); empty, or failing,
    // where the platform can't, and the backend asks for them now and then instead.
    SocketOpener open_socket;
    // The user file that keeps this device's id: one per player, when one program has several,
    // as tests do.
    std::string device_file = "online_device.txt";
    // The game's version (ADR 0129), which sign_in tells the services: one they find too old is
    // UpdateRequired. Modes, lobbies and servers carry it too, from the runtime, as
    // "<mode>@<version>", so matchmaking puts together only players of one version.
    std::string version;
};

// Where to play: a dedicated server, and the key it shows (ADR 0118), which the player insists
// on.
struct Match {
    std::string address;
    std::uint16_t port = 0;
    // 64 hexadecimal digits; empty when the server doesn't encrypt.
    std::string server_key;
    // A lobby started on the relay (ADR 0123): the room's code, with no address and port, and the
    // host's key in `server_key`. Connect to "relay:<code>"; the lobby's owner is the host.
    std::string relay;
};

// One of the game's relays (ADR 0130), as online services hand them out: in a region, and making
// room codes that start with `prefix`, so a room's code says which relay it is on.
struct Relay {
    std::string region;
    // One of runtime::relay::k_code_letters, as the relay's [relay] code_prefix.
    std::string prefix;
    std::string address;
    std::uint16_t port = 0;
};

// The relay a ticket is for: the one whose prefix starts `room`, when joining a room; else the
// one in `region`; else the first. Null when there are none, or no relay has `room`.
[[nodiscard]] inline const Relay* pick_relay(const std::vector<Relay>& relays,
                                             std::string_view region, std::string_view room) {
    if (relays.empty()) {
        return nullptr;
    }
    if (!room.empty()) {
        for (const Relay& relay : relays) {
            if (!relay.prefix.empty() && room.starts_with(relay.prefix)) {
                return &relay;
            }
        }
        // A relay without a prefix makes any code, so only it can have the room.
        return relays.size() == 1 && relays.front().prefix.empty() ? &relays.front() : nullptr;
    }
    for (const Relay& relay : relays) {
        if (relay.region == region) {
            return &relay;
        }
    }
    return &relays.front();
}

// What a dedicated server tells matchmaking about itself.
struct Server {
    // Unique among the game's servers; the same after a restart.
    std::string id;
    // Where players reach it: an address or name, and its port.
    std::string address;
    std::uint16_t port = 0;
    std::string server_key;
    // Which matches it plays, as find_match names them.
    std::string mode;
};

// A player as others see them: the account's id, and the name they chose, unique in the game.
struct Player {
    std::string id;
    std::string name;

    friend bool operator==(const Player&, const Player&) = default;
};

// What a player is doing, as their friends see it.
enum class Activity {
    Offline,
    // In the game, not in a lobby or match.
    Online,
    // In a lobby, which friends may join.
    InLobby,
    Playing,
};

enum class FriendState {
    Friend,
    // This player asked them; they haven't answered.
    Asked,
    // They asked this player: add_friend accepts.
    AskedYou,
    Blocked,
};

struct Friend {
    Player player;
    FriendState state = FriendState::Friend;
    // Only for friends; others show as Offline.
    Activity activity = Activity::Offline;
    // The lobby they are in, when InLobby.
    std::string lobby;

    friend bool operator==(const Friend&, const Friend&) = default;
};

struct LobbyMember {
    Player player;
    bool ready = false;

    friend bool operator==(const LobbyMember&, const LobbyMember&) = default;
};

struct Lobby {
    std::string id;
    // Short, for telling a friend: 5 letters and digits, none that look alike.
    std::string code;
    std::string mode;
    // The member who may start it, change its data and close it: the first, then the oldest.
    std::string owner;
    // Whether find_lobbies lists it; anyone with the code may join either way.
    bool listed = false;
    std::uint32_t max_players = 2;
    std::vector<LobbyMember> members;
    // The game's own, set by the owner: a map, rules, anything.
    std::string data;

    friend bool operator==(const Lobby&, const Lobby&) = default;
};

struct LobbyDesc {
    std::string mode;
    std::uint32_t max_players = 2;
    bool listed = false;
    std::string data;
};

// A lobby as find_lobbies lists it.
struct LobbySummary {
    std::string id;
    std::string mode;
    std::string owner_name;
    std::uint32_t players = 0;
    std::uint32_t max_players = 2;
};

// Ranked play (ADR 0131) ----------------------------------------------------------------------

// What a dedicated server reports of a ranked match: each player's account and score.
struct Score {
    std::string player;
    std::int32_t score = 0;
};

// A player in a ranked match that ended: their score, and their rating before and after it.
struct PlayerResult {
    Player player;
    std::int32_t score = 0;
    Rating before;
    Rating after;

    friend bool operator==(const PlayerResult&, const PlayerResult&) = default;
};

// One of a player's ranked matches, as their history keeps it.
struct PastMatch {
    // As the game names it, without a version.
    std::string mode;
    // When it ended: milliseconds since 1970.
    std::int64_t ended_ms = 0;
    std::vector<PlayerResult> players;

    friend bool operator==(const PastMatch&, const PastMatch&) = default;
};

struct LeaderboardEntry {
    // 1 for the best.
    std::uint32_t rank = 0;
    Player player;
    Rating rating;

    friend bool operator==(const LeaderboardEntry&, const LeaderboardEntry&) = default;
};

enum class LeaderboardRange {
    // The best players.
    Top,
    // This player and those around them; nothing before their first ranked match.
    AroundMe,
};

// How a player can be found again on another device (ADR 0152): with neither, whoever loses this
// device loses the player.
struct LinkedAccounts {
    // Store accounts, by player_account's names, such as "google".
    std::vector<std::string> accounts;
    // Whether they have a recovery code. The code itself is shown only when it is made.
    bool recovery_code = false;

    [[nodiscard]] bool recoverable() const {
        return recovery_code || !accounts.empty();
    }

    friend bool operator==(const LinkedAccounts&, const LinkedAccounts&) = default;
};

enum class EventKind {
    // The player signed in, as `player`, with `name`; `token` proves it to dedicated servers.
    SignedIn,
    // find_match found `match`, or a lobby this player is in started on it.
    MatchFound,
    // A request failed, for `message`: signing in, finding a match or offering the server, or one
    // of the others below. A banned player's sign-in fails, saying until when and why.
    Failed,
    // cancel_match stopped the search.
    Cancelled,
    // set_name changed the player's name to `player_name`.
    NameSet,
    // The friends list, `friends`, changed: at the first presence, and when anyone's state or
    // activity changes.
    FriendsChanged,
    // `from` asked to be this player's friend.
    FriendAsked,
    // `from` invited this player to `lobby.id`.
    Invited,
    // This player is in `lobby`, which changed: joined, someone came, left or was ready, or the
    // data changed.
    LobbyChanged,
    // This player left the lobby, or it closed, for `message`.
    LobbyLeft,
    // `text` from `from`, in this player's lobby.
    LobbyMessage,
    // find_lobbies' answer: `lobbies`.
    LobbiesFound,
    // For a dedicated server: the player whose token was given to verify_player as `ticket` is
    // `from`. A token that isn't anyone's, or services that can't be reached, are Failed with the
    // same ticket: the server decides whether such a player plays.
    PlayerVerified,
    // For a dedicated server: ban() took effect for `from`, with `ticket` 0; or the player whose
    // token was given to verify_player as `ticket` is banned, `message` saying for how long and
    // why.
    Banned,
    // request_relay_ticket's answer: `token` is the ticket, for Network::set_relay_ticket. When the
    // services hand out relays (ADR 0130), match.address and match.port say which, for
    // Network::use_relay, and `text` its region; when they're empty, the game's own
    // [network.relay].
    RelayTicket,
    // sign_in found this version of the game too old to play online (ADR 0129): `text` is the
    // oldest the services take. The game asks the player to update, as through its store's page.
    UpdateRequired,
    // For a dedicated server: report_result recorded a ranked match of `text`, its mode: `results`
    // has each player's score and rating, before and after, for the server to tell its players.
    ResultRecorded,
    // For a dedicated server: request_rematch made a new ranked match of `text` for the same
    // players, to play on the same server without matchmaking; report its result as the first's.
    RematchReady,
    // request_match_history's answer: `history`, the newest first.
    MatchHistory,
    // request_leaderboard's answer, for the mode in `text`: `leaderboard`, the best first.
    LeaderboardFound,
    // Data kept for a player (ADR 0150), each with the request's `ticket` and, in `from.id`, the
    // player it was for. A failed request is Failed with the same ticket.
    //
    // load_data's or load_player_data's answer: the entries there are, in `data`.
    DataLoaded,
    // save_data or save_player_data saved every entry: `data` has them, with their new versions.
    DataSaved,
    // Nothing was saved, as something else changed an entry first: `data` has the current copy of
    // each entry that changed, with an empty version if it was removed. Work out the change again
    // from those, and save again.
    DataConflict,
    // Finding a player again (ADR 0152). After sign_in_with and sign_in_with_code, SignedIn says
    // who this device's player is now; another than before leaves their lobby and search.
    //
    // request_accounts' answer: `accounts`.
    AccountsFound,
    // link_account linked the account in `text` to this player, in place of another of its kind.
    AccountLinked,
    // The account in `text` already has another player, and nothing changed: the game asks which
    // to play, and to change, asks the store for a new proof and calls sign_in_with.
    AccountInUse,
    // unlink_account unlinked the account in `text`.
    AccountUnlinked,
    // No player has the account given to sign_in_with, in `text`, or the code given to
    // sign_in_with_code, with `text` empty. Nothing changed.
    NoSuchPlayer,
    // request_recovery_code's answer: `text` is the player's code, for them to write down. It
    // isn't kept anywhere it could be read again, and the one before it no longer works.
    RecoveryCode,
    // delete_player deleted the player and all that was kept for them. Nobody is signed in: the
    // next sign_in makes a new player.
    PlayerDeleted,
};

struct Event {
    EventKind kind = EventKind::Failed;
    // This player's id, after signing in.
    std::string player;
    Match match;
    std::string message;
    std::string player_name;
    std::string token;
    Player from;
    std::vector<Friend> friends;
    Lobby lobby;
    std::vector<LobbySummary> lobbies;
    std::string text;
    std::uint32_t ticket = 0;
    std::vector<PlayerResult> results;
    std::vector<PastMatch> history;
    std::vector<LeaderboardEntry> leaderboard;
    std::vector<DataEntry> data;
    LinkedAccounts accounts;
};

class OnlineService {
public:
    static constexpr std::string_view k_module_interface = "online_services";

    virtual ~OnlineService() = default;

    // Whether there is a service behind it. `null` has none, and its requests fail.
    [[nodiscard]] virtual bool available() const = 0;

    // Called once, before any request.
    [[nodiscard]] virtual core::Result<void> start(const Context& context) = 0;

    // Signs the player in, with an id for this device kept in the user folder, so the player needs
    // no account. Answered with SignedIn or Failed. find_match signs in first if needed.
    virtual void sign_in() = 0;

    // Looks for players for a match of `mode` and a server for it. Answered with MatchFound,
    // Failed, or Cancelled after cancel_match.
    virtual void find_match(std::string_view mode) = 0;
    virtual void cancel_match() = 0;

    // For a dedicated server: offers it to matchmaking until the program ends, and keeps saying
    // it is there. Failed answers a refusal.
    virtual void offer_server(const Server& server) = 0;
    // How many players are on the offered server now: one with any isn't handed out again.
    virtual void set_server_players(std::uint32_t players) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;

    // Whether the calls below are there. Each has a default that does nothing, for backends
    // without them; the runtime answers them with Failed.
    [[nodiscard]] virtual bool social() const {
        return false;
    }

    // Whether lobbies', friends' and invites' changes reach this player as they happen, over a
    // realtime connection open now (ADR 0133). Otherwise they arrive when the backend next asks,
    // within a second for a lobby and a few for friends.
    [[nodiscard]] virtual bool realtime() const {
        return false;
    }

    // Names: 3 to 16 letters, digits, '_' and '-', not already someone's. NameSet or Failed.
    virtual void set_name(std::string_view /*name*/) {}

    // Says what this player is doing, and keeps saying it while signed in, which also keeps the
    // friends list fresh: FriendsChanged, FriendAsked and Invited arrive while it is said.
    virtual void set_activity(Activity /*activity*/) {}

    // Asks the player with this name to be a friend, or accepts if they asked. FriendsChanged.
    virtual void add_friend(std::string_view /*name*/) {}
    // Ends a friendship, refuses or withdraws an ask, or unblocks. FriendsChanged.
    virtual void remove_friend(std::string_view /*player_id*/) {}
    virtual void block(std::string_view /*player_id*/) {}

    // Makes a lobby, with this player in it as owner. LobbyChanged.
    virtual void create_lobby(const LobbyDesc& /*desc*/) {}
    // By id or code. LobbyChanged, or Failed when it is full, started or gone.
    virtual void join_lobby(std::string_view /*id_or_code*/) {}
    virtual void leave_lobby() {}
    virtual void find_lobbies(std::string_view /*mode*/) {}
    // To a friend: Invited arrives at theirs.
    virtual void invite(std::string_view /*player_id*/) {}
    virtual void set_ready(bool /*ready*/) {}
    // The owner's only.
    virtual void set_lobby_data(std::string_view /*data*/) {}
    virtual void send_lobby_message(std::string_view /*text*/) {}
    // The owner's, with every member ready: matchmaking gives the lobby one free server, and
    // every member gets MatchFound.
    virtual void start_lobby() {}
    // The same, when the owner hosts the match through the relay, in `room`, with `host_key` its
    // encryption key: every member gets MatchFound with match.relay, the owner too.
    virtual void start_lobby_on_relay(std::string_view /*room*/, std::string_view /*host_key*/) {}
    // A ticket that lets this signed-in player use the game's relay for a few minutes: RelayTicket,
    // or Failed, as for a banned player or a game without one. With several relays (ADR 0130), the
    // one in `region` to host, or the one with room `room` to join it; either may be empty.
    virtual void request_relay_ticket(std::string_view /*region*/, std::string_view /*room*/) {}

    // For a dedicated server: who the player who gave `token` is. PlayerVerified, Banned or Failed,
    // with `ticket`, which the server chooses, such as the player's peer.
    virtual void verify_player(std::uint32_t /*ticket*/, std::string_view /*token*/) {}
    // For a dedicated server: keeps the player out of matchmaking, lobbies and every server for
    // `minutes`, saying why when they sign in. Banned or Failed.
    virtual void ban(std::string_view /*player_id*/, std::string_view /*reason*/,
                     double /*minutes*/) {}

    // Ranked play (ADR 0131). Which modes are ranked is the services' setting, never the game's:
    // find_match pairs players of those by their ratings, on dedicated servers only. Whether the
    // calls below are there; each has a default that does nothing, which the runtime answers with
    // Failed.
    [[nodiscard]] virtual bool ranked() const {
        return false;
    }
    // For a dedicated server, once a ranked match on it ends: each player's score, a higher one
    // winning. The services rate only a match they made on this server for exactly these players,
    // and only once. ResultRecorded or Failed.
    virtual void report_result(std::span<const Score> /*scores*/) {}
    // For a dedicated server, after report_result: another ranked match for the same players.
    // RematchReady or Failed.
    virtual void request_rematch(std::span<const std::string> /*players*/) {}
    // This player's last `count` ranked matches, at most 20. MatchHistory or Failed.
    virtual void request_match_history(std::uint32_t /*count*/) {}
    // `count` players of `mode`'s leaderboard, at most 50, ordered by rating. LeaderboardFound or
    // Failed.
    virtual void request_leaderboard(std::string_view /*mode*/, LeaderboardRange /*range*/,
                                     std::uint32_t /*count*/) {}

    // Data kept for each player (ADR 0150). Whether the calls below are there; each has a default
    // that does nothing, which the runtime answers with Failed. `ticket` is the game's choice, and
    // comes back with the answer.
    [[nodiscard]] virtual bool player_data() const {
        return false;
    }
    // This player's entries of both kinds with these keys, or all of them for none. DataLoaded or
    // Failed.
    virtual void load_data(std::uint32_t /*ticket*/, std::span<const std::string> /*keys*/) {}
    // Saves this player's own entries, all or none. DataSaved, DataConflict or Failed.
    virtual void save_data(std::uint32_t /*ticket*/, std::span<const DataEntry> /*entries*/) {}
    // The same for a dedicated server: any player's entries of both kinds, and saving what the
    // game gives them, for several players at once if need be.
    virtual void load_player_data(std::uint32_t /*ticket*/, std::string_view /*player_id*/,
                                  std::span<const std::string> /*keys*/) {}
    virtual void save_player_data(std::uint32_t /*ticket*/,
                                  std::span<const DataEntry> /*entries*/) {}

    // Finding a player again on another device, and deleting them (ADR 0152). Whether the calls
    // below are there; each has a default that does nothing, which the runtime answers with Failed.
    [[nodiscard]] virtual bool accounts() const {
        return false;
    }
    // How this player can be found again. AccountsFound or Failed.
    virtual void request_accounts() {}
    // Links a store account to this player. AccountLinked, AccountInUse or Failed.
    virtual void link_account(const player_account::Proof& /*proof*/) {}
    // By its name, such as "google". AccountUnlinked or Failed.
    virtual void unlink_account(std::string_view /*account*/) {}
    // Makes this player a new recovery code, in place of any before. RecoveryCode or Failed.
    virtual void request_recovery_code() {}
    // Makes this device's player the one with this account or code, from now on. SignedIn,
    // NoSuchPlayer or Failed. The player before is left as they were: when they can't be found
    // again, tell the person first.
    virtual void sign_in_with(const player_account::Proof& /*proof*/) {}
    virtual void sign_in_with_code(std::string_view /*code*/) {}
    // Deletes this device's player and all that is kept for them, for good. PlayerDeleted or
    // Failed.
    virtual void delete_player() {}
};

} // namespace dream::online_services
