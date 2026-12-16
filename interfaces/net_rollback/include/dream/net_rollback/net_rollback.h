#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dream::net_rollback {

// Rollback (ADR 0120): every player's program runs the whole game, from every player's inputs, and
// only inputs are sent. A program doesn't wait for the others' inputs: it guesses that each player
// still does what they last did, and when an input arrives that differs from the guess, it goes back
// to the frame before it and plays again to the present. The game must be deterministic: the same
// state and inputs give the same next state on every machine.
//
// A backend keeps the inputs, decides when to go back, and turns inputs into messages and back; it
// knows nothing of the game's state or the network. The runtime's Rollback saves and loads the
// game's state and sends the messages.

struct SessionDesc {
    // Two to eight players, numbered from 0.
    std::uint8_t players = 2;
    // This program's player.
    std::uint8_t local = 0;
    // Frames between a player's input and the frame it is used in. Each hides that much of the
    // network's delay, so fewer guesses are wrong, but makes the game answer later.
    std::uint32_t input_delay = 2;
    // The most frames this program runs past the newest frame it has everyone's inputs for. It
    // waits beyond that, rather than go back further.
    std::uint32_t max_prediction = 8;
    // The checksums of every this-many frames are compared between players, to find a game that
    // isn't deterministic; 0 compares none.
    std::uint32_t checksum_interval = 10;
};

// What the runtime does next, in order: go back to a saved frame, or play one frame.
struct Request {
    enum class Kind : std::uint8_t { Load, Advance };

    Kind kind = Kind::Advance;
    // Load: the frame whose saved state to load. Advance: the frame played, which starts from the
    // state saved for it and ends at the state of the next.
    std::uint32_t frame = 0;
    // Advance: one input per player, in the game's own bytes, guessed where not yet known.
    std::vector<std::vector<std::byte>> inputs;
    // Advance: the frame was played before, and is played again because an input differed from
    // its guess. Sounds and effects of a frame played again were already started.
    bool replaying = false;
};

struct Stats {
    // Frames played, not counting those played again.
    std::uint64_t frames = 0;
    // Times the program went back, and the frames it played again.
    std::uint64_t rollbacks = 0;
    std::uint64_t replayed_frames = 0;
    // Frames this program waited, because it was too far past the others' inputs.
    std::uint64_t waits = 0;
    // Checksums compared with another player's, and how many differed.
    std::uint64_t checksums_compared = 0;
    std::uint64_t desyncs = 0;
    // The first frame whose checksum differed, if any did.
    std::optional<std::uint32_t> first_desync;
    // Inputs and checksums refused from other players, for frames further ahead than an honest
    // player can be (ADR 0121).
    std::uint64_t refused = 0;
};

class RollbackBackend {
public:
    static constexpr const char* k_module_interface = "net_rollback";

    virtual ~RollbackBackend() = default;

    [[nodiscard]] virtual bool available() const = 0;

    // Starts a session at frame 0, whose state the runtime saves first. Forgets any session before.
    virtual void start(const SessionDesc& desc) = 0;
    virtual void stop() = 0;

    // The next frame to play.
    [[nodiscard]] virtual std::uint32_t frame() const = 0;
    // Whether this program may play its next frame: false while it is max_prediction frames past
    // the others' inputs.
    [[nodiscard]] virtual bool can_advance() const = 0;
    // Takes this player's input for the next frame, used input_delay frames later, and adds to
    // `requests` what to do to play it: a Load when an input that came since differed from its
    // guess, the frames since played again, then the frame itself. Does nothing, but count a wait,
    // when can_advance is false.
    virtual void advance(std::span<const std::byte> local_input, std::vector<Request>& requests) = 0;
    // The runtime saved the state at the start of `frame`, with this checksum of its bytes.
    virtual void saved(std::uint32_t frame, std::uint64_t checksum) = 0;

    // Reads a message from `player`.
    virtual void read(std::uint8_t player, std::span<const std::byte> message) = 0;
    // Writes a message for `player`: this player's inputs it may not have, what it has sent this
    // player, and checksums to compare.
    virtual void write(std::uint8_t player, std::vector<std::byte>& message) = 0;

    // How many frames this program is ahead of `player`: each compares its frame with the newest
    // the other's messages said, which are late by the time a message takes, and they swap what
    // they found, so that delay cancels out. Above 1, it should wait a frame now and then, so
    // neither runs ahead and keeps the other guessing.
    [[nodiscard]] virtual float frames_ahead(std::uint8_t player) const = 0;
    // The checksum of the state at the start of `frame`, once every input before it is known, so it
    // can't change; none before that, or if it wasn't saved or is too old to keep.
    [[nodiscard]] virtual std::optional<std::uint64_t> confirmed_checksum(std::uint32_t frame) const = 0;
    // The newest frame with every player's input known.
    [[nodiscard]] virtual std::optional<std::uint32_t> confirmed_frame() const = 0;

    [[nodiscard]] virtual Stats stats() const = 0;
};

} // namespace dream::net_rollback
