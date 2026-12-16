// Rollback from inputs alone (ADR 0120). Each player's inputs go to every other player in every
// message, from the first one that player hasn't confirmed, so a lost message costs nothing but a
// later arrival. A player's input that hasn't come yet is guessed to be the last one that has; when
// it comes and differs from a guess already played, the next frame goes back to the frame of that
// input and plays the frames since again.
//
// A message:  'R' 1 frame lead next-wanted first-input input-count { size bytes }
//             checksum-count { frame checksum(8 bytes, little-endian) }
// frame is the sender's next frame to play; lead how far the sender's frame is past the newest the
// receiver's messages said, plus 1024; next-wanted the first of the receiver's inputs the sender
// lacks; first-input the frame of the first input sent. Numbers are unsigned LEB128 varints.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/net_rollback/net_rollback.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace net_rollback;

constexpr std::byte k_kind{'R'};
constexpr std::byte k_version{1};
// The most inputs one message carries; the rest go in the next.
constexpr std::uint32_t k_most_inputs = 128;
// The newest confirmed checksums sent in each message.
constexpr std::size_t k_checksums_sent = 4;
// Checksums kept, to compare with the other players' and to answer confirmed_checksum.
constexpr std::size_t k_checksums_kept = 512;
// An input larger than this is refused, so a bad message can't use up memory.
constexpr std::size_t k_largest_input = 1024;
// What a lead is sent as, so it is never negative.
constexpr std::int64_t k_lead_offset = 1024;

class Writer {
public:
    explicit Writer(std::vector<std::byte>& bytes) : m_bytes(bytes) {}

    void byte(std::byte value) {
        m_bytes.push_back(value);
    }
    void number(std::uint64_t value) {
        while (value >= 0x80) {
            m_bytes.push_back(static_cast<std::byte>((value & 0x7f) | 0x80));
            value >>= 7;
        }
        m_bytes.push_back(static_cast<std::byte>(value));
    }
    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            m_bytes.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xff));
        }
    }
    void bytes(std::span<const std::byte> data) {
        number(data.size());
        m_bytes.insert(m_bytes.end(), data.begin(), data.end());
    }

private:
    std::vector<std::byte>& m_bytes;
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : m_bytes(bytes) {}

    std::byte byte() {
        if (m_at >= m_bytes.size()) {
            m_ok = false;
            return std::byte{0};
        }
        return m_bytes[m_at++];
    }
    std::uint64_t number() {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const auto part = static_cast<std::uint64_t>(byte());
            value |= (part & 0x7f) << shift;
            if ((part & 0x80) == 0) {
                return value;
            }
        }
        m_ok = false;
        return 0;
    }
    std::uint32_t frame() {
        const std::uint64_t value = number();
        if (value > 0xffffffffu) {
            m_ok = false;
        }
        return static_cast<std::uint32_t>(value);
    }
    std::uint64_t u64() {
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(byte()) << (8 * i);
        }
        return value;
    }
    std::span<const std::byte> bytes() {
        const std::uint64_t size = number();
        if (!m_ok || size > k_largest_input || size > m_bytes.size() - m_at) {
            m_ok = false;
            return {};
        }
        const std::span<const std::byte> data = m_bytes.subspan(m_at, static_cast<std::size_t>(size));
        m_at += static_cast<std::size_t>(size);
        return data;
    }
    [[nodiscard]] bool ok() const {
        return m_ok;
    }
    [[nodiscard]] bool at_end() const {
        return m_at == m_bytes.size();
    }

private:
    std::span<const std::byte> m_bytes;
    std::size_t m_at = 0;
    bool m_ok = true;
};

using Bytes = std::vector<std::byte>;

class InputsRollback final : public RollbackBackend {
public:
    bool available() const override {
        return true;
    }

    void start(const SessionDesc& desc) override {
        stop();
        m_desc = desc;
        m_desc.players = std::clamp<std::uint8_t>(desc.players, 2, 8);
        m_desc.local = std::min<std::uint8_t>(desc.local, m_desc.players - 1);
        m_players.assign(m_desc.players, Player{});
        // Nobody presses anything in the frames before the first input can be used.
        for (Player& player : m_players) {
            player.known = static_cast<std::int64_t>(m_desc.input_delay) - 1;
        }
        m_started = true;
    }

    void stop() override {
        m_started = false;
        m_players.clear();
        m_frame = 0;
        m_rollback_to.reset();
        m_guesses.clear();
        m_checksums.clear();
        m_stats = {};
    }

    std::uint32_t frame() const override {
        return m_frame;
    }

    bool can_advance() const override {
        if (!m_started) {
            return false;
        }
        // Frames already played on a guess of some other player's input.
        const std::int64_t guessed =
            static_cast<std::int64_t>(m_frame) - (known_by_others() + 1);
        return guessed < static_cast<std::int64_t>(m_desc.max_prediction);
    }

    void advance(std::span<const std::byte> local_input, std::vector<Request>& requests) override {
        if (!can_advance()) {
            if (m_started) {
                ++m_stats.waits;
            }
            return;
        }
        Player& local = m_players[m_desc.local];
        const std::uint32_t input_frame = m_frame + m_desc.input_delay;
        local.inputs[input_frame] = Bytes(local_input.begin(), local_input.end());
        local.known = input_frame;

        if (m_rollback_to.has_value() && *m_rollback_to < m_frame) {
            const std::uint32_t from = *m_rollback_to;
            requests.push_back(Request{.kind = Request::Kind::Load, .frame = from});
            ++m_stats.rollbacks;
            m_stats.replayed_frames += m_frame - from;
            m_guesses.erase(m_guesses.lower_bound(from), m_guesses.end());
            for (std::uint32_t frame = from; frame < m_frame; ++frame) {
                requests.push_back(play(frame, true));
            }
        }
        m_rollback_to.reset();
        requests.push_back(play(m_frame, false));
        ++m_frame;
        ++m_stats.frames;
        forget_old();
    }

    void saved(std::uint32_t frame, std::uint64_t checksum) override {
        m_checksums[frame] = checksum;
        while (m_checksums.size() > k_checksums_kept) {
            m_checksums.erase(m_checksums.begin());
        }
        compare_checksums();
    }

    void read(std::uint8_t from, std::span<const std::byte> message) override {
        if (!m_started || from >= m_players.size() || from == m_desc.local) {
            return;
        }
        Reader reader(message);
        if (reader.byte() != k_kind || reader.byte() != k_version) {
            return;
        }
        const std::uint32_t their_frame = reader.frame();
        const std::uint64_t their_lead = reader.number();
        const std::uint32_t next_wanted = reader.frame();
        const std::uint32_t first = reader.frame();
        const std::uint64_t count = reader.number();
        if (!reader.ok() || count > k_most_inputs) {
            return;
        }
        std::vector<std::pair<std::uint32_t, Bytes>> inputs;
        for (std::uint64_t i = 0; i < count; ++i) {
            const std::span<const std::byte> data = reader.bytes();
            inputs.emplace_back(first + static_cast<std::uint32_t>(i), Bytes(data.begin(), data.end()));
        }
        const std::uint64_t checksum_count = reader.number();
        if (!reader.ok() || checksum_count > k_checksums_sent * 4) {
            return;
        }
        std::vector<std::pair<std::uint32_t, std::uint64_t>> checksums;
        for (std::uint64_t i = 0; i < checksum_count; ++i) {
            const std::uint32_t frame = reader.frame();
            checksums.emplace_back(frame, reader.u64());
        }
        if (!reader.ok() || !reader.at_end()) {
            return;
        }

        Player& player = m_players[from];
        if (their_frame >= player.their_frame) {
            player.their_frame = their_frame;
            player.their_lead = static_cast<std::int64_t>(std::min<std::uint64_t>(their_lead, 2 * k_lead_offset)) -
                                k_lead_offset;
        }
        player.wants_from = std::max(player.wants_from, next_wanted);
        // An honest player is at most max_prediction frames past the inputs of ours it has, which
        // are input_delay frames ahead of our frame, and its inputs are input_delay ahead of its
        // frame: anything further ahead is refused, so a changed program can't fill memory with
        // frames that never come (ADR 0121).
        const std::uint64_t furthest = static_cast<std::uint64_t>(m_frame) +
                                       2 * m_desc.input_delay + m_desc.max_prediction + 8;
        for (auto& [frame, data] : inputs) {
            if (static_cast<std::int64_t>(frame) <= player.known) {
                continue;
            }
            if (frame > furthest) {
                ++m_stats.refused;
                continue;
            }
            take_input(from, frame, std::move(data));
        }
        for (const auto& [frame, checksum] : checksums) {
            if (frame > furthest) {
                ++m_stats.refused;
                continue;
            }
            player.checksums[frame] = checksum;
        }
        compare_checksums();
    }

    void write(std::uint8_t to, std::vector<std::byte>& message) override {
        message.clear();
        if (!m_started || to >= m_players.size() || to == m_desc.local) {
            return;
        }
        const Player& local = m_players[m_desc.local];
        const Player& player = m_players[to];
        Writer writer(message);
        writer.byte(k_kind);
        writer.byte(k_version);
        writer.number(m_frame);
        writer.number(static_cast<std::uint64_t>(std::clamp<std::int64_t>(
            lead(player) + k_lead_offset, 0, 2 * k_lead_offset)));
        writer.number(static_cast<std::uint64_t>(player.known + 1));
        const std::uint32_t first = player.wants_from;
        const std::int64_t last = local.known;
        const std::uint32_t count =
            last < static_cast<std::int64_t>(first)
                ? 0
                : std::min<std::uint32_t>(static_cast<std::uint32_t>(last - first + 1), k_most_inputs);
        writer.number(first);
        writer.number(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto found = local.inputs.find(first + i);
            writer.bytes(found != local.inputs.end() ? std::span<const std::byte>(found->second)
                                                     : std::span<const std::byte>{});
        }
        std::vector<std::pair<std::uint32_t, std::uint64_t>> sent;
        if (m_desc.checksum_interval > 0) {
            for (auto it = m_checksums.rbegin();
                 it != m_checksums.rend() && sent.size() < k_checksums_sent; ++it) {
                if (it->first % m_desc.checksum_interval == 0 && is_confirmed(it->first)) {
                    sent.emplace_back(it->first, it->second);
                }
            }
        }
        writer.number(sent.size());
        for (const auto& [frame, checksum] : sent) {
            writer.number(frame);
            writer.u64(checksum);
        }
    }

    float frames_ahead(std::uint8_t player) const override {
        if (!m_started || player >= m_players.size() || player == m_desc.local) {
            return 0.0f;
        }
        // Ours is late by the time their message took, and theirs by the time ours took: half the
        // difference is how far apart the two frames are.
        return static_cast<float>(lead(m_players[player]) - m_players[player].their_lead) * 0.5f;
    }

    std::optional<std::uint64_t> confirmed_checksum(std::uint32_t frame) const override {
        if (!is_confirmed(frame)) {
            return std::nullopt;
        }
        const auto found = m_checksums.find(frame);
        if (found == m_checksums.end()) {
            return std::nullopt;
        }
        return found->second;
    }

    std::optional<std::uint32_t> confirmed_frame() const override {
        if (!m_started) {
            return std::nullopt;
        }
        std::int64_t known = m_players[m_desc.local].known;
        for (const Player& player : m_players) {
            known = std::min(known, player.known);
        }
        if (known < 0) {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(known);
    }

    Stats stats() const override {
        return m_stats;
    }

private:
    struct Player {
        // Inputs by frame: every one from the newest frames on, so guesses can be checked.
        std::map<std::uint32_t, Bytes> inputs;
        // Every input up to this frame is known; -1 when none is.
        std::int64_t known = -1;
        // The player's next frame to play, as their newest message said, and how far ahead of this
        // program they judged themselves then.
        std::uint32_t their_frame = 0;
        std::int64_t their_lead = 0;
        // The first of this program's inputs the player lacks.
        std::uint32_t wants_from = 0;
        // Their confirmed checksums, by frame, not yet compared.
        std::map<std::uint32_t, std::uint64_t> checksums;
    };

    // The newest frame whose inputs from every other player are known.
    [[nodiscard]] std::int64_t known_by_others() const {
        std::int64_t known = std::numeric_limits<std::int64_t>::max();
        for (std::size_t i = 0; i < m_players.size(); ++i) {
            if (i != m_desc.local) {
                known = std::min(known, m_players[i].known);
            }
        }
        return known == std::numeric_limits<std::int64_t>::max() ? -1 : known;
    }

    // How far this program's frame is past the newest one `player` said it had.
    [[nodiscard]] std::int64_t lead(const Player& player) const {
        return static_cast<std::int64_t>(m_frame) - static_cast<std::int64_t>(player.their_frame);
    }

    // Whether the state at the start of `frame` can no longer change: every input before it is
    // known, and it has been played up to.
    [[nodiscard]] bool is_confirmed(std::uint32_t frame) const {
        const std::optional<std::uint32_t> known = confirmed_frame();
        const std::int64_t last_known = known.has_value() ? static_cast<std::int64_t>(*known) : -1;
        return static_cast<std::int64_t>(frame) <= last_known + 1 && frame <= m_frame;
    }

    // `player`'s input for `frame`, or the guess: the newest one known before it, or nothing.
    [[nodiscard]] Bytes input_for(std::uint8_t player, std::uint32_t frame, bool& guessed) const {
        const Player& p = m_players[player];
        if (frame < m_desc.input_delay) {
            guessed = false;
            return {};
        }
        if (static_cast<std::int64_t>(frame) <= p.known) {
            guessed = false;
            const auto found = p.inputs.find(frame);
            return found != p.inputs.end() ? found->second : Bytes{};
        }
        guessed = true;
        if (p.known < 0) {
            return {};
        }
        const auto found = p.inputs.find(static_cast<std::uint32_t>(p.known));
        return found != p.inputs.end() ? found->second : Bytes{};
    }

    Request play(std::uint32_t frame, bool replaying) {
        Request request{.kind = Request::Kind::Advance, .frame = frame, .replaying = replaying};
        request.inputs.resize(m_players.size());
        for (std::size_t i = 0; i < m_players.size(); ++i) {
            bool guessed = false;
            request.inputs[i] = input_for(static_cast<std::uint8_t>(i), frame, guessed);
            if (guessed) {
                m_guesses[frame][static_cast<std::uint8_t>(i)] = request.inputs[i];
            }
        }
        return request;
    }

    void take_input(std::uint8_t from, std::uint32_t frame, Bytes data) {
        Player& player = m_players[from];
        // Inputs arrive in order, from the first the receiver wanted.
        if (static_cast<std::int64_t>(frame) != player.known + 1) {
            return;
        }
        const auto guessed_frame = m_guesses.find(frame);
        if (guessed_frame != m_guesses.end()) {
            const auto guess = guessed_frame->second.find(from);
            if (guess != guessed_frame->second.end()) {
                if (guess->second != data) {
                    m_rollback_to = std::min(m_rollback_to.value_or(frame), frame);
                    // The states after it were played on the wrong guess: their checksums come
                    // again when they are played again, and until then none is compared.
                    m_checksums.erase(m_checksums.upper_bound(frame), m_checksums.end());
                }
                guessed_frame->second.erase(guess);
                if (guessed_frame->second.empty()) {
                    m_guesses.erase(guessed_frame);
                }
            }
        }
        player.inputs[frame] = std::move(data);
        player.known = frame;
    }

    void compare_checksums() {
        for (Player& player : m_players) {
            for (auto it = player.checksums.begin(); it != player.checksums.end();) {
                const std::optional<std::uint64_t> ours = confirmed_checksum(it->first);
                if (!ours.has_value()) {
                    // Too old to have kept: never comparable.
                    if (!m_checksums.empty() && it->first < m_checksums.begin()->first) {
                        it = player.checksums.erase(it);
                    } else {
                        ++it;
                    }
                    continue;
                }
                ++m_stats.checksums_compared;
                if (*ours != it->second) {
                    ++m_stats.desyncs;
                    if (!m_stats.first_desync.has_value() || it->first < *m_stats.first_desync) {
                        m_stats.first_desync = it->first;
                    }
                }
                it = player.checksums.erase(it);
            }
        }
    }

    // Keeps the inputs a rollback, a guess or another player may still need.
    void forget_old() {
        const std::int64_t confirmed = confirmed_frame().has_value()
                                           ? static_cast<std::int64_t>(*confirmed_frame())
                                           : -1;
        // Frames from the next one to play are still to come, and those after the newest frame
        // with every input known may be played again: a player's inputs may be ahead of both.
        const std::int64_t needed_from = std::min(confirmed + 1, static_cast<std::int64_t>(m_frame));
        for (std::size_t i = 0; i < m_players.size(); ++i) {
            Player& player = m_players[i];
            // The newest known input is the guess for the frames after it.
            std::int64_t keep_from = std::min(player.known, needed_from);
            if (i == m_desc.local) {
                for (std::size_t j = 0; j < m_players.size(); ++j) {
                    if (j != m_desc.local) {
                        keep_from = std::min<std::int64_t>(keep_from, m_players[j].wants_from);
                    }
                }
            }
            if (keep_from > 0) {
                player.inputs.erase(player.inputs.begin(),
                                    player.inputs.lower_bound(static_cast<std::uint32_t>(keep_from)));
            }
        }
        if (needed_from > 0) {
            m_guesses.erase(m_guesses.begin(),
                            m_guesses.lower_bound(static_cast<std::uint32_t>(needed_from)));
        }
    }

    SessionDesc m_desc;
    bool m_started = false;
    std::vector<Player> m_players;
    std::uint32_t m_frame = 0;
    // The oldest frame whose guess turned out wrong, to go back to.
    std::optional<std::uint32_t> m_rollback_to;
    // The guesses played, by frame and player, until the real inputs come.
    std::map<std::uint32_t, std::map<std::uint8_t, Bytes>> m_guesses;
    // This program's checksums, by frame.
    std::map<std::uint32_t, std::uint64_t> m_checksums;
    Stats m_stats;
};

core::Result<std::unique_ptr<RollbackBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<RollbackBackend>{std::make_unique<InputsRollback>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_rollback_inputs(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<RollbackBackend>{.name = "inputs", .create = &create});
}

} // namespace dream::modules
