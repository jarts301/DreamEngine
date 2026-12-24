#pragma once

#include "dream/core/result.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::player_account {

// The account a player has with a store or platform (ADR 0152), such as Google Play Games: a
// backend asks it for a proof of who the player is, which online services check with the store and
// then link to the game's player, or find the player by. The engine's backends are `null`, which
// has no accounts, and `local`, whose account is made up, for tests; a game adds those of its
// stores as modules of its own (ADR 0083, 0093).

// The accounts online services know how to check.
inline constexpr std::string_view k_google = "google";
inline constexpr std::string_view k_apple = "apple";
inline constexpr std::string_view k_steam = "steam";
inline constexpr std::string_view k_game_center = "game_center";
// `local`'s made-up ones, which only services set up for tests take.
inline constexpr std::string_view k_test = "test";

// Proves who the player is, to online services only: whoever has it can sign in as them. Most
// stores' are good once and for a few minutes, so ask for one just before each use.
struct Proof {
    // One of the names above.
    std::string account;
    // google: Play Games' server auth code, or an ID token. apple: the identity token. steam: the
    // session ticket, in hexadecimal. test: the account's name.
    std::string token;
    // What else the store gives, by name. game_center, which has no token: "player_id",
    // "bundle_id", "timestamp_seconds", "salt", "signature" and "public_key_url".
    std::vector<std::pair<std::string, std::string>> details;

    [[nodiscard]] std::string_view detail(std::string_view name) const {
        for (const auto& [key, value] : details) {
            if (key == name) {
                return value;
            }
        }
        return {};
    }
};

enum class EventKind {
    // request_proof's answer: `proof`, and `name`, the player's name in the store, if it gives one.
    Proved,
    // The player isn't signed in to the store, or closed its dialog.
    Cancelled,
    // The store couldn't answer, for `message`.
    Failed,
};

struct Event {
    EventKind kind = EventKind::Failed;
    Proof proof;
    std::string name;
    std::string message;
};

enum class Ask {
    // Only if the store knows the player already, as when the game starts: no dialog.
    Silently,
    // The store may show its dialog, as when the player presses a button.
    Player,
};

class PlayerAccountService {
public:
    static constexpr std::string_view k_module_interface = "player_account";

    virtual ~PlayerAccountService() = default;

    // Whether there is a store behind it. `null` has none, and its requests are Failed.
    [[nodiscard]] virtual bool available() const = 0;

    // Which account it proves, one of the names above; empty when there is none.
    [[nodiscard]] virtual std::string_view account() const = 0;

    // Called once, before any request.
    [[nodiscard]] virtual core::Result<void> start() = 0;

    // Asks the store for a new proof. Answered with Proved, Cancelled or Failed.
    virtual void request_proof(Ask ask) = 0;

    // Called once a frame: appends the results that arrived since the last call to `events`.
    virtual void poll(std::vector<Event>& events) = 0;
};

} // namespace dream::player_account
