#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::anti_cheat {

// Cheat detection (ADR 0121). A host or dedicated server never trusts its players: the network
// refuses what is too much or too large, replication refuses inputs faster than real time, and the
// game refuses what its rules don't allow. Each refusal is reported here, about the player who sent
// it, and a backend decides what to do: nothing, a warning, or a kick. Games use it through the
// runtime's AntiCheat.

// A player, by the host's number for their connection (a net_transport::PeerId).
using PlayerId = std::uint32_t;

enum class Kind : std::uint8_t {
    // More messages a second than [network.limits] allows.
    TooManyMessages,
    // More bytes a second than [network.limits] allows.
    TooManyBytes,
    // One message larger than [network.limits] allows.
    MessageTooLarge,
    // Inputs faster than the game's steps, as a speed hack sends them.
    TooManyInputs,
    // An input or message the game's rules don't allow, such as a throw from where the player
    // isn't.
    InvalidInput,
    // A rollback checksum differed from this player's. Either player may be at fault.
    Desync,
};

inline constexpr std::size_t k_kinds = 6;

[[nodiscard]] constexpr std::string_view name(Kind kind) {
    switch (kind) {
    case Kind::TooManyMessages:
        return "too_many_messages";
    case Kind::TooManyBytes:
        return "too_many_bytes";
    case Kind::MessageTooLarge:
        return "message_too_large";
    case Kind::TooManyInputs:
        return "too_many_inputs";
    case Kind::InvalidInput:
        return "invalid_input";
    case Kind::Desync:
        return "desync";
    }
    return "unknown";
}

struct Report {
    PlayerId player = 0;
    Kind kind = Kind::InvalidInput;
    // How many times since the last report of this kind about this player; sources report at most
    // about once a second for each.
    std::uint32_t count = 1;
    // For the log: what was refused, in a game's words.
    std::string detail;
};

struct Verdict {
    enum class Action : std::uint8_t {
        // The player is suspected: logged, and the game may tell them.
        Warn,
        // The player is to be disconnected.
        Kick,
    };

    PlayerId player = 0;
    Action action = Action::Warn;
    // Why, in words a player can read.
    std::string reason;
    // For a kick: how long the player's account is kept out of the game, where the game knows it
    // (ADR 0122); 0 for no ban.
    double ban_minutes = 0.0;
};

struct Stats {
    std::uint64_t reports = 0;
    std::uint64_t warnings = 0;
    std::uint64_t kicks = 0;
};

class AntiCheatBackend {
public:
    static constexpr std::string_view k_module_interface = "anti_cheat";

    virtual ~AntiCheatBackend() = default;

    // Whether reports lead anywhere. `null`'s don't: the runtime only logs them.
    [[nodiscard]] virtual bool available() const = 0;

    // A report, `now_seconds` from any start, never going back.
    virtual void report(const Report& report, double now_seconds) = 0;

    // Appends what was decided since the last call to `verdicts`.
    virtual void poll(double now_seconds, std::vector<Verdict>& verdicts) = 0;

    // A player left: forgets them.
    virtual void forget(PlayerId player) = 0;

    // How suspect a player is, as the backend counts it; nullopt for one it knows nothing of.
    [[nodiscard]] virtual std::optional<double> score(PlayerId player) const = 0;

    [[nodiscard]] virtual Stats stats() const = 0;
};

} // namespace dream::anti_cheat
