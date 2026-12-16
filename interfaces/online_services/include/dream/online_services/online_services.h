#pragma once

#include "dream/core/result.h"
#include "dream/core/user_files.h"
#include "dream/platform/platform.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::online_services {

// Online services: signing a player in, and matchmaking that hands out a dedicated server to play
// on (ADR 0119). As with the store's services (ADR 0094), nothing waits: a game starts requests,
// and the results arrive as events, gathered once a frame by poll.
//
// A dedicated server takes part too: it offers itself to matchmaking, and says how many play on
// it, so a busy server isn't handed out. The engine's backends are `nakama`, for Nakama servers,
// `local`, which matches within the program, for tests, and `null`, which has no services.

// Sends one request and gives the answer, from any thread. The runtime sends through the platform.
using Sender = std::function<core::Result<platform::HttpResponse>(const platform::HttpRequest&)>;

struct Context {
    // The game's user folder, for what a backend keeps between runs, such as the device's id.
    core::UserFiles files;
    Sender send;
    // The user file that keeps this device's id: one per player, when one program has several,
    // as tests do.
    std::string device_file = "online_device.txt";
};

// Where to play: a dedicated server, and the key it shows (ADR 0118), which the player insists
// on.
struct Match {
    std::string address;
    std::uint16_t port = 0;
    // 64 hexadecimal digits; empty when the server doesn't encrypt.
    std::string server_key;
};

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

enum class EventKind {
    // The player signed in, as `player`.
    SignedIn,
    // find_match found `match`.
    MatchFound,
    // A request failed, for `message`: signing in, finding a match or offering the server.
    Failed,
    // cancel_match stopped the search.
    Cancelled,
};

struct Event {
    EventKind kind = EventKind::Failed;
    std::string player;
    Match match;
    std::string message;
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
};

} // namespace dream::online_services
