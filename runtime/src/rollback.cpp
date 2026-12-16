#include "dream/runtime/rollback.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/network.h"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace dream::runtime {

using net_rollback::Request;
using net_rollback::RollbackBackend;
using net_transport::Delivery;
using net_transport::Event;

namespace {

// A program this many frames ahead of another skips a step now and then.
constexpr float k_ahead_to_pace = 1.5f;
// Steps between skipped ones, so pacing is gentle.
constexpr std::uint32_t k_steps_between_paces = 6;

} // namespace

Rollback::Rollback() = default;
Rollback::~Rollback() = default;

core::Result<RollbackSettings> Rollback::read_settings(const core::Config& config) {
    RollbackSettings settings;
    for (const auto& [key, field, least, most] :
         {std::tuple{std::string_view("rollback.input_delay"), &settings.input_delay, 0, 30},
          std::tuple{std::string_view("rollback.max_prediction"), &settings.max_prediction, 1, 60},
          std::tuple{std::string_view("rollback.checksum_interval"), &settings.checksum_interval, 0,
                     100000}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<std::int64_t> value = config.get_int(key);
        if (!value.has_value() || *value < least || *value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from {} to {}", key, least, most)};
        }
        *field = static_cast<std::uint32_t>(*value);
    }
    return settings;
}

core::Result<void> Rollback::initialize(App& app, Network& network) {
    if (!app.has_module<RollbackBackend>()) {
        DREAM_LOG_INFO("The project lists no net_rollback module, so it has no rollback");
        m_network = &network;
        return {};
    }
    core::Result<std::unique_ptr<RollbackBackend>> created = app.create_module<RollbackBackend>();
    if (!created.has_value()) {
        return created.error();
    }
    return initialize(app.config(), std::move(created).value(), network);
}

core::Result<void> Rollback::initialize(const core::Config& config,
                                        std::unique_ptr<RollbackBackend> backend,
                                        Network& network) {
    core::Result<RollbackSettings> settings = read_settings(config);
    if (!settings.has_value()) {
        return settings.error();
    }
    m_settings = settings.value();
    m_backend = std::move(backend);
    m_network = &network;
    return {};
}

bool Rollback::available() const {
    return m_backend != nullptr && m_backend->available() && m_network != nullptr &&
           m_network->available();
}

core::Result<void> Rollback::start(std::span<const net_transport::PeerId> peers,
                                   std::uint8_t local) {
    stop();
    if (!available()) {
        return core::Error{core::ErrorCode::NotFound,
                           "Rollback needs a net_rollback module and a network"};
    }
    if (peers.size() < 2 || peers.size() > 8 || local >= peers.size()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A rollback match has two to eight players, this one among them"};
    }
    m_peers.assign(peers.begin(), peers.end());
    m_local = local;
    // A rollback goes back at most max_prediction frames, to a state saved at most that long ago.
    m_saved.assign(m_settings.max_prediction + 2, Saved{});
    m_backend->start(net_rollback::SessionDesc{.players = static_cast<std::uint8_t>(peers.size()),
                                               .local = local,
                                               .input_delay = m_settings.input_delay,
                                               .max_prediction = m_settings.max_prediction,
                                               .checksum_interval = m_settings.checksum_interval});
    m_playing = true;
    m_disconnected = false;
    m_unreported.assign(peers.size(), Unreported{});
    m_steps_since_pace = 0;
    m_paced = 0;
    save(0);
    DREAM_LOG_INFO("Rollback match: player {} of {}, {} frames of input delay", local + 1,
                   peers.size(), m_settings.input_delay);
    return {};
}

void Rollback::stop() {
    if (m_backend != nullptr) {
        m_backend->stop();
    }
    m_playing = false;
    m_peers.clear();
    m_saved.clear();
}

void Rollback::update() {
    if (!m_playing || m_network == nullptr) {
        return;
    }
    for (const Event& event : m_network->events()) {
        const auto player = std::ranges::find(m_peers, event.peer);
        if (player == m_peers.end() ||
            static_cast<std::size_t>(player - m_peers.begin()) == m_local) {
            continue;
        }
        if (event.kind == Event::Kind::Disconnected) {
            if (!m_disconnected) {
                DREAM_LOG_WARNING("Player {} left the rollback match", player - m_peers.begin() + 1);
            }
            m_disconnected = true;
        } else if (event.kind == Event::Kind::Received && event.channel == k_channel) {
            const auto index = static_cast<std::size_t>(player - m_peers.begin());
            const net_rollback::Stats before = m_backend->stats();
            m_backend->read(static_cast<std::uint8_t>(index), event.data);
            count_reports(index, before);
        }
    }
    send_reports();
}

void Rollback::count_reports(std::size_t player, const net_rollback::Stats& before) {
    const net_rollback::Stats after = m_backend->stats();
    m_unreported[player].refused += after.refused - before.refused;
    m_unreported[player].desyncs += after.desyncs - before.desyncs;
}

void Rollback::send_reports() {
    const std::uint32_t now = frame();
    for (std::size_t player = 0; player < m_unreported.size(); ++player) {
        Unreported& unreported = m_unreported[player];
        if ((unreported.refused == 0 && unreported.desyncs == 0) ||
            (unreported.reported_at != 0 && now - unreported.reported_at < 60)) {
            continue;
        }
        unreported.reported_at = std::max<std::uint32_t>(now, 1);
        for (const auto& [count, kind, what] :
             {std::tuple{&unreported.refused, anti_cheat::Kind::TooManyInputs,
                         "inputs further ahead than the game can be"},
              std::tuple{&unreported.desyncs, anti_cheat::Kind::Desync,
                         "checksums that differ from this program's"}}) {
            if (*count == 0) {
                continue;
            }
            const std::string detail = std::format("{} {}", *count, what);
            DREAM_LOG_WARNING("Rollback player {}: {}", player + 1, detail);
            if (on_report) {
                on_report(anti_cheat::Report{.player = m_peers[player],
                                             .kind = kind,
                                             .count = static_cast<std::uint32_t>(*count),
                                             .detail = detail});
            }
            *count = 0;
        }
    }
}

bool Rollback::step(std::span<const std::byte> local_input) {
    if (!m_playing) {
        return false;
    }
    bool advanced = false;
    if (pace()) {
        ++m_paced;
    } else {
        m_requests.clear();
        m_backend->advance(local_input, m_requests);
        for (const Request& request : m_requests) {
            if (request.kind == Request::Kind::Load) {
                if (!load(request.frame)) {
                    DREAM_LOG_ERROR("Rollback couldn't load frame {}", request.frame);
                }
                continue;
            }
            if (on_advance) {
                on_advance(request.frame, request.inputs, request.replaying);
            }
            save(request.frame + 1);
            advanced = advanced || !request.replaying;
        }
    }
    send();
    return advanced;
}

bool Rollback::pace() {
    ++m_steps_since_pace;
    if (m_steps_since_pace < k_steps_between_paces || !m_backend->can_advance()) {
        return false;
    }
    float ahead = 0.0f;
    for (std::size_t player = 0; player < m_peers.size(); ++player) {
        if (player != m_local) {
            ahead = std::max(ahead, m_backend->frames_ahead(static_cast<std::uint8_t>(player)));
        }
    }
    if (ahead < k_ahead_to_pace) {
        return false;
    }
    m_steps_since_pace = 0;
    return true;
}

void Rollback::send() {
    for (std::size_t player = 0; player < m_peers.size(); ++player) {
        if (player == m_local) {
            continue;
        }
        m_backend->write(static_cast<std::uint8_t>(player), m_message);
        if (!m_message.empty()) {
            // A peer that has gone only fails the send; update() reports it.
            (void)m_network->send(m_peers[player], k_channel, Delivery::Unreliable, m_message);
        }
    }
}

void Rollback::save(std::uint32_t frame) {
    Saved& saved = m_saved[frame % m_saved.size()];
    NetWriter writer;
    if (on_save) {
        on_save(writer);
    }
    saved.bytes = std::move(writer.buffer());
    saved.frame = frame;
    saved.valid = true;
    const std::uint64_t desyncs = m_backend->stats().desyncs;
    m_backend->saved(frame, checksum(saved.bytes));
    // Found now that this program's checksum came, after the other's: with two players, theirs.
    if (const std::uint64_t found = m_backend->stats().desyncs - desyncs; found > 0) {
        for (std::size_t player = 0; player < m_unreported.size(); ++player) {
            if (player != m_local) {
                m_unreported[player].desyncs += found;
            }
        }
    }
}

bool Rollback::load(std::uint32_t frame) {
    const Saved& saved = m_saved[frame % m_saved.size()];
    if (!saved.valid || saved.frame != frame || !on_load) {
        return false;
    }
    NetReader reader(saved.bytes);
    return on_load(reader);
}

std::uint32_t Rollback::frame() const {
    return m_backend != nullptr ? m_backend->frame() : 0;
}

std::optional<std::uint32_t> Rollback::confirmed_frame() const {
    return m_backend != nullptr ? m_backend->confirmed_frame() : std::nullopt;
}

std::optional<std::uint64_t> Rollback::confirmed_checksum(std::uint32_t frame) const {
    return m_backend != nullptr ? m_backend->confirmed_checksum(frame) : std::nullopt;
}

Rollback::Stats Rollback::stats() const {
    Stats stats;
    if (m_backend != nullptr) {
        stats.backend = m_backend->stats();
    }
    stats.paced = m_paced;
    return stats;
}

std::uint64_t Rollback::checksum(std::span<const std::byte> bytes) {
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (const std::byte byte : bytes) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 0x100000001b3ull;
    }
    return hash;
}

} // namespace dream::runtime
