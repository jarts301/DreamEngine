#pragma once

#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/net_rollback/net_rollback.h"
#include "dream/net_transport/net_transport.h"
#include "dream/runtime/replication.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace dream::runtime {

class App;
class Network;

struct RollbackSettings {
    // Frames between a player's input and the frame it is used in.
    std::uint32_t input_delay = 2;
    // The most frames played on guesses of the others' inputs before waiting for them.
    std::uint32_t max_prediction = 8;
    // The checksums of every this-many frames are compared between players; 0 compares none.
    std::uint32_t checksum_interval = 10;
};

// Players' games kept alike by rollback (ADR 0120):
//
//     [modules.windows]
//     net_rollback = ["inputs", "null"]
//
//     [rollback]               # Optional.
//     input_delay = 2          # Frames between pressing and seeing it.
//     max_prediction = 8       # Frames played ahead of the others' inputs before waiting.
//     checksum_interval = 10   # Frames between checksums compared, to find what isn't deterministic.
//
// Every player's program runs the whole game, and only inputs are sent. The game keeps its state
// where Rollback can save and load it, and plays one frame from every player's input at a time:
//
//     rollback.on_save = [&](NetWriter& writer) { writer.put(m_state.x)...; };
//     rollback.on_load = [&](NetReader& reader) { m_state.x = reader.get<...>()...; return reader.ok(); };
//     rollback.on_advance = [&](std::uint32_t frame, std::span<const std::vector<std::byte>> inputs,
//                               bool replaying) {
//         ...play one frame: inputs[player] is each player's, empty before their first...
//     };
//     rollback.start(peers, local);           // peers[player]: the Network's peer for each other.
//     Each frame, after Network::update:  rollback.update();
//     Each fixed step:                    rollback.step(my_input_bytes);
//
// A frame is played at once with a guess of the others' inputs, the last each sent. When an input
// comes that differs from its guess, the state is loaded from before it and the frames since are
// played again, with `replaying`: start no sounds or effects then, they were started the first time.
// The game must be deterministic: the same state and inputs make the same next state on every
// machine, so it uses integers or core::Fixed, a core::DeterministicRandom kept in its state, and no
// clock but the frame. Checksums of the saved states are compared, and stats().backend.desyncs
// counts those that differed.
//
// Rollback sends and reads its messages on channel k_channel, unreliably; the game's own go on the
// others.
class Rollback {
public:
    static constexpr std::uint8_t k_channel = Replication::k_channel;

    struct Stats {
        net_rollback::Stats backend;
        // Steps skipped so the others could catch up, because this program ran ahead of them.
        std::uint64_t paced = 0;
    };

    Rollback();
    ~Rollback();

    Rollback(const Rollback&) = delete;
    Rollback& operator=(const Rollback&) = delete;

    [[nodiscard]] static core::Result<RollbackSettings> read_settings(const core::Config& config);

    // Creates the project's net_rollback backend, if it lists one, to send through `network`.
    [[nodiscard]] core::Result<void> initialize(App& app, Network& network);
    [[nodiscard]] core::Result<void>
    initialize(const core::Config& config, std::unique_ptr<net_rollback::RollbackBackend> backend,
               Network& network);

    [[nodiscard]] bool available() const;

    // Starts a match at frame 0 between peers.size() players, two to eight: this program is
    // `local`, and peers[player] is the Network's peer of each other player. Saves frame 0 first,
    // so call it with the game's starting state in place. Fails without a backend or network.
    [[nodiscard]] core::Result<void> start(std::span<const net_transport::PeerId> peers,
                                           std::uint8_t local);
    void stop();
    [[nodiscard]] bool playing() const noexcept {
        return m_playing;
    }
    // A player's peer disconnected since the match started.
    [[nodiscard]] bool disconnected() const noexcept {
        return m_disconnected;
    }

    // Each frame, after Network::update: reads the other players' messages.
    void update();
    // Each fixed step: plays the next frame with this player's input, going back first if a guess
    // was wrong, and sends this player's inputs. False when it waited instead, for the others.
    bool step(std::span<const std::byte> local_input);

    // The next frame to play.
    [[nodiscard]] std::uint32_t frame() const;
    [[nodiscard]] std::uint8_t local() const noexcept {
        return m_local;
    }
    [[nodiscard]] std::size_t players() const noexcept {
        return m_peers.size();
    }
    // The newest frame with every player's input known, and the checksum of a frame's starting
    // state once it can no longer change.
    [[nodiscard]] std::optional<std::uint32_t> confirmed_frame() const;
    [[nodiscard]] std::optional<std::uint64_t> confirmed_checksum(std::uint32_t frame) const;

    // Writes the game's state.
    std::function<void(NetWriter& writer)> on_save;
    // Reads it back; false if it couldn't.
    std::function<bool(NetReader& reader)> on_load;
    // Plays `frame` from every player's input, in order of player.
    std::function<void(std::uint32_t frame, std::span<const std::vector<std::byte>> inputs,
                       bool replaying)>
        on_advance;

    // Another player sent inputs this program refused, or a checksum that differed from this
    // program's, about once a second at most (ADR 0121). With two players a desync is the other
    // one's, or this program's: the runtime's AntiCheat only logs desyncs, unless told to weigh
    // them.
    std::function<void(const anti_cheat::Report& report)> on_report;

    [[nodiscard]] Stats stats() const;
    [[nodiscard]] const RollbackSettings& settings() const noexcept {
        return m_settings;
    }

    // FNV-1a, 64 bits: what the saved states' checksums are.
    [[nodiscard]] static std::uint64_t checksum(std::span<const std::byte> bytes);

private:
    void save(std::uint32_t frame);
    bool load(std::uint32_t frame);
    void send();
    // Whether to skip this step, so the others catch up.
    [[nodiscard]] bool pace();

    std::unique_ptr<net_rollback::RollbackBackend> m_backend;
    Network* m_network = nullptr;
    RollbackSettings m_settings;
    std::vector<net_transport::PeerId> m_peers;
    std::uint8_t m_local = 0;
    bool m_playing = false;
    bool m_disconnected = false;
    // Saved states, by frame modulo their count.
    struct Saved {
        std::uint32_t frame = 0;
        bool valid = false;
        std::vector<std::byte> bytes;
    };
    std::vector<Saved> m_saved;
    std::vector<net_rollback::Request> m_requests;
    std::vector<std::byte> m_message;
    std::uint32_t m_steps_since_pace = 0;
    std::uint64_t m_paced = 0;
    // By player: refused and desyncs not yet reported, and the frame they last were.
    struct Unreported {
        std::uint64_t refused = 0;
        std::uint64_t desyncs = 0;
        std::uint32_t reported_at = 0;
    };
    std::vector<Unreported> m_unreported;
    void count_reports(std::size_t player, const net_rollback::Stats& before);
    void send_reports();
};

} // namespace dream::runtime
