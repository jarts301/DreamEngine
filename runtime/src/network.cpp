#include "dream/runtime/network.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/program.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace dream::runtime {

using namespace net_transport;

namespace {

// A resent reliable message gives up after this many tries, as a real one would disconnect.
constexpr int k_most_resends = 10;

} // namespace

SimulatedTransport::SimulatedTransport(std::unique_ptr<TransportBackend> inner,
                                       NetworkConditions conditions, std::uint64_t seed,
                                       Clock clock)
    : m_inner(std::move(inner)), m_conditions(conditions), m_clock(std::move(clock)),
      m_random(seed) {}

SimulatedTransport::~SimulatedTransport() {
    close();
}

double SimulatedTransport::now() const {
    if (m_clock) {
        return m_clock();
    }
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

double SimulatedTransport::one_way() {
    std::uniform_real_distribution<double> spread(-1.0, 1.0);
    const double jitter = m_conditions.jitter_ms > 0.0 ? m_conditions.jitter_ms * spread(m_random)
                                                       : 0.0;
    return std::max(0.0, m_conditions.latency_ms * 0.5 + jitter);
}

bool SimulatedTransport::lost() {
    if (m_conditions.loss <= 0.0) {
        return false;
    }
    std::uniform_real_distribution<double> roll(0.0, 1.0);
    return roll(m_random) < m_conditions.loss;
}

double SimulatedTransport::arrival(bool reliable) {
    double due = now() + one_way();
    if (reliable) {
        // A resend waits for the loss to be noticed: about a round trip.
        const double resend = std::max(m_conditions.latency_ms, 1.0);
        for (int tries = 0; tries < k_most_resends && lost(); ++tries) {
            due += resend;
        }
    }
    return due;
}

bool SimulatedTransport::available() const {
    return m_inner->available();
}

core::Result<void> SimulatedTransport::host(const HostDesc& desc) {
    return m_inner->host(desc);
}

core::Result<PeerId> SimulatedTransport::connect(const ConnectDesc& desc) {
    return m_inner->connect(desc);
}

core::Result<void> SimulatedTransport::search(const SearchDesc& desc) {
    return m_inner->search(desc);
}

core::Result<void> SimulatedTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                            std::span<const std::byte> data) {
    if (!m_peers.contains(peer)) {
        return core::Error{core::ErrorCode::NotFound, std::format("Peer {} isn't connected", peer)};
    }
    const bool reliable = delivery == Delivery::Reliable;
    if (!reliable && lost()) {
        ++m_dropped;
        return {};
    }
    double due = arrival(reliable);
    if (reliable) {
        double& last = m_last_out[{peer, channel}];
        due = std::max(due, last);
        last = due;
    }
    m_outgoing.push_back(Outgoing{.due = due,
                                  .peer = peer,
                                  .channel = channel,
                                  .delivery = delivery,
                                  .data = {data.begin(), data.end()}});
    return {};
}

void SimulatedTransport::release_outgoing(double until, PeerId only) {
    // In the order they are due; equal times keep the order they were sent in.
    std::ranges::stable_sort(m_outgoing, {}, &Outgoing::due);
    std::vector<Outgoing> waiting;
    for (Outgoing& message : m_outgoing) {
        if (message.due > until && (only == 0 || message.peer != only)) {
            waiting.push_back(std::move(message));
            continue;
        }
        if (const core::Result<void> sent =
                m_inner->send(message.peer, message.channel, message.delivery, message.data);
            !sent.has_value()) {
            DREAM_LOG_WARNING("A simulated message wasn't sent: {}", sent.error().message);
        }
    }
    m_outgoing = std::move(waiting);
}

void SimulatedTransport::disconnect(PeerId peer) {
    // What was sent before goes first, as the transport's own disconnect promises.
    release_outgoing(now(), peer);
    m_inner->disconnect(peer);
}

void SimulatedTransport::poll(std::vector<Event>& events) {
    const double time = now();
    release_outgoing(time);

    std::vector<Event> heard;
    m_inner->poll(heard);
    for (Event& event : heard) {
        const PeerId peer = event.peer;
        double due = time;
        switch (event.kind) {
        case Event::Kind::Found:
            events.push_back(std::move(event));
            continue;
        case Event::Kind::Connected:
            m_peers.insert(peer);
            due = time + one_way();
            m_connected_due[peer] = due;
            break;
        case Event::Kind::Received: {
            const bool reliable = event.delivery == Delivery::Reliable;
            if (!reliable && lost()) {
                ++m_dropped;
                continue;
            }
            due = arrival(reliable);
            if (reliable) {
                double& last = m_last_in[{peer, event.channel}];
                due = std::max(due, last);
                last = due;
            }
            break;
        }
        case Event::Kind::Disconnected:
            m_peers.erase(peer);
            due = time + one_way();
            break;
        }
        if (const auto connected = m_connected_due.find(peer); connected != m_connected_due.end()) {
            due = std::max(due, connected->second);
        }
        double& latest = m_latest_in[peer];
        if (event.kind == Event::Kind::Disconnected) {
            due = std::max(due, latest);
        }
        latest = std::max(latest, due);
        m_incoming.push_back(Incoming{.due = due, .order = m_order++, .event = std::move(event)});
    }

    std::ranges::sort(m_incoming, [](const Incoming& a, const Incoming& b) {
        return a.due != b.due ? a.due < b.due : a.order < b.order;
    });
    std::vector<Incoming> waiting;
    for (Incoming& incoming : m_incoming) {
        if (incoming.due > time) {
            waiting.push_back(std::move(incoming));
            continue;
        }
        if (incoming.event.kind == Event::Kind::Disconnected) {
            const PeerId peer = incoming.event.peer;
            m_connected_due.erase(peer);
            m_latest_in.erase(peer);
            std::erase_if(m_last_in, [peer](const auto& entry) { return entry.first.first == peer; });
            std::erase_if(m_last_out,
                          [peer](const auto& entry) { return entry.first.first == peer; });
        }
        events.push_back(std::move(incoming.event));
    }
    m_incoming = std::move(waiting);
}

PeerStats SimulatedTransport::stats(PeerId peer) const {
    PeerStats stats = m_inner->stats(peer);
    if (m_peers.contains(peer)) {
        stats.round_trip_ms += m_conditions.latency_ms;
        stats.packet_loss = std::max(stats.packet_loss, m_conditions.loss);
    }
    return stats;
}

std::uint16_t SimulatedTransport::port() const {
    return m_inner->port();
}

void SimulatedTransport::close() {
    // What was sent before goes first here too, such as a goodbye.
    std::erase_if(m_outgoing,
                  [this](const Outgoing& message) { return !m_peers.contains(message.peer); });
    release_outgoing(std::numeric_limits<double>::infinity());
    m_incoming.clear();
    m_last_out.clear();
    m_last_in.clear();
    m_connected_due.clear();
    m_latest_in.clear();
    m_peers.clear();
    m_inner->close();
}

Network::~Network() {
    close();
}

core::Result<NetworkConditions> Network::read_conditions(const core::Config& config) {
    NetworkConditions conditions;
    for (const auto& [key, field, most] :
         {std::tuple{std::string_view("network.simulate.latency_ms"), &conditions.latency_ms,
                     10000.0},
          std::tuple{std::string_view("network.simulate.jitter_ms"), &conditions.jitter_ms,
                     10000.0},
          std::tuple{std::string_view("network.simulate.loss"), &conditions.loss, 0.99}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || *value < 0.0 || *value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from 0 to {}", key, most)};
        }
        *field = *value;
    }
    return conditions;
}

core::Result<NetworkLimits> Network::read_limits(const core::Config& config) {
    NetworkLimits limits;
    double largest = static_cast<double>(limits.largest_message);
    for (const auto& [key, field, most] :
         {std::tuple{std::string_view("network.limits.messages_per_second"),
                     &limits.messages_per_second, 1'000'000.0},
          std::tuple{std::string_view("network.limits.bytes_per_second"), &limits.bytes_per_second,
                     1'000'000'000.0},
          std::tuple{std::string_view("network.limits.largest_message"), &largest,
                     1'000'000'000.0}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || *value < 0.0 || *value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from 0 to {}", key, most)};
        }
        *field = *value;
    }
    limits.largest_message = static_cast<std::size_t>(largest);
    return limits;
}

core::Result<EncryptionSettings> Network::read_encryption(const core::Config& config) {
    EncryptionSettings settings;
    if (config.contains("network.encryption.key_file")) {
        const std::optional<std::string_view> file =
            config.get_string("network.encryption.key_file");
        if (!file.has_value() || file->empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'network.encryption.key_file' must name a user file"};
        }
        settings.key_file = std::string(*file);
    }
    if (config.contains("network.encryption.server_key")) {
        const std::optional<std::string_view> text =
            config.get_string("network.encryption.server_key");
        if (text.has_value() && text->empty()) {
            return settings;
        }
        const std::optional<net_crypto::Key> key =
            text.has_value() ? parse_key(*text) : std::nullopt;
        if (!key.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'network.encryption.server_key' must be 64 hexadecimal "
                               "digits, as the server shows its key"};
        }
        settings.server_key = key;
    }
    return settings;
}

namespace {

// This end's identity: kept in `settings.key_file` when it names one, and made new otherwise.
core::Result<net_crypto::KeyPair> identity(net_crypto::CryptoBackend& crypto,
                                           const EncryptionSettings& settings,
                                           const core::UserFiles* files) {
    if (settings.key_file.empty() || files == nullptr) {
        return crypto.generate_key_pair();
    }
    const core::Result<std::string> kept = files->read(settings.key_file);
    if (kept.has_value()) {
        std::string_view text = kept.value();
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
            text.remove_suffix(1);
        }
        const std::optional<net_crypto::Key> secret = parse_key(text);
        if (!secret.has_value()) {
            return core::Error{core::ErrorCode::ParseError,
                               std::format("The network key in user file '{}' isn't 64 "
                                           "hexadecimal digits",
                                           settings.key_file)};
        }
        return crypto.key_pair(*secret);
    }
    if (kept.error().code != core::ErrorCode::NotFound) {
        return kept.error();
    }
    core::Result<net_crypto::KeyPair> made = crypto.generate_key_pair();
    if (!made.has_value()) {
        return made;
    }
    if (core::Result<void> written =
            files->write(settings.key_file, key_text(made.value().secret_key) + "\n");
        !written.has_value()) {
        return written.error();
    }
    DREAM_LOG_INFO("Made a network key, kept in user file '{}'", settings.key_file);
    return made;
}

} // namespace

core::Result<void> Network::initialize(App& app) {
    if (!app.has_module<TransportBackend>()) {
        DREAM_LOG_INFO("The project lists no net_transport module, so it has no network");
        return {};
    }
    core::Result<std::unique_ptr<TransportBackend>> backend = app.create_module<TransportBackend>();
    if (!backend.has_value()) {
        return backend.error();
    }
    std::unique_ptr<net_crypto::CryptoBackend> crypto;
    if (app.has_module<net_crypto::CryptoBackend>()) {
        core::Result<std::unique_ptr<net_crypto::CryptoBackend>> created =
            app.create_module<net_crypto::CryptoBackend>();
        if (!created.has_value()) {
            return created.error();
        }
        crypto = std::move(created).value();
    }
    const core::UserFiles files = app.files().user_files();
    return initialize(app.config(), std::move(backend).value(), std::move(crypto), &files);
}

core::Result<void> Network::initialize(const core::Config& config,
                                       std::unique_ptr<TransportBackend> backend,
                                       std::unique_ptr<net_crypto::CryptoBackend> crypto,
                                       const core::UserFiles* files) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "The network needs a backend"};
    }
    const core::Result<NetworkConditions> conditions = read_conditions(config);
    if (!conditions.has_value()) {
        return conditions.error();
    }
    const core::Result<EncryptionSettings> encryption = read_encryption(config);
    if (!encryption.has_value()) {
        return encryption.error();
    }
    const core::Result<NetworkLimits> limits = read_limits(config);
    if (!limits.has_value()) {
        return limits.error();
    }
    const core::Result<ConnectionLimits> connections = ConnectionLimits::read(config);
    if (!connections.has_value()) {
        return connections.error();
    }
    const core::Result<RelaySettings> relay = RelaySettings::read(config);
    if (!relay.has_value()) {
        return relay.error();
    }
    const core::Result<ReconnectSettings> reconnect = ReconnectSettings::read(config);
    if (!reconnect.has_value()) {
        return reconnect.error();
    }
    std::string version(config.get_string("network.version").value_or(game_version()));
    if (version.size() > ReconnectingTransport::k_longest_game_version) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'network.version' has at most {} characters",
                                       ReconnectingTransport::k_longest_game_version)};
    }
    close();
    m_version = std::move(version);
    m_limits = limits.value();
    m_encryption = nullptr;
    m_reconnecting = nullptr;
    // Next to the transport, so a player still connecting is counted from its first packet, and
    // one turned away costs no keys (ADR 0130).
    auto gate = std::make_unique<ConnectionGate>(std::move(backend), connections.value());
    m_gate = gate.get();
    // Under the simulation and the encryption: the relay passes on what is already encrypted.
    auto relayed = std::make_unique<RelayTransport>(std::move(gate), relay.value());
    m_relay = relayed.get();
    m_backend = std::move(relayed);
    if (conditions.value().any()) {
        const NetworkConditions& simulated = conditions.value();
        DREAM_LOG_INFO("Simulating a network with {} ms more latency, {} ms of jitter and {:.0f}% "
                       "loss",
                       simulated.latency_ms, simulated.jitter_ms, simulated.loss * 100.0);
        const auto seed = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        m_backend = std::make_unique<SimulatedTransport>(std::move(m_backend), simulated, seed);
    }
    // Outside the simulation, so what it loses and reorders is what encryption must handle.
    if (crypto == nullptr || !crypto->available()) {
        DREAM_LOG_WARNING("The network's messages aren't encrypted: list net_crypto = "
                          "[\"sodium\"] to encrypt them");
    } else {
        core::Result<net_crypto::KeyPair> own = identity(*crypto, encryption.value(), files);
        if (!own.has_value()) {
            return own.error();
        }
        auto encrypted = std::make_unique<EncryptedTransport>(
            std::move(m_backend), std::move(crypto), own.value(), encryption.value().server_key);
        m_encryption = encrypted.get();
        m_backend = std::move(encrypted);
        DREAM_LOG_INFO("Encrypting the network's messages");
    }
    // Above the encryption, so a session's token travels encrypted and a player checks the host
    // it connects to again.
    if (reconnect.value().enabled) {
        auto reconnecting = std::make_unique<ReconnectingTransport>(
            std::move(m_backend), reconnect.value(), m_encryption);
        m_reconnecting = reconnecting.get();
        m_reconnecting->set_game_version(m_version);
        m_backend = std::move(reconnecting);
    }
    return {};
}

void Network::set_version(std::string version) {
    m_version = std::move(version);
    if (m_reconnecting != nullptr) {
        m_reconnecting->set_game_version(m_version);
    }
}

std::string Network::version_problem() const {
    return m_reconnecting != nullptr ? m_reconnecting->problem() : std::string();
}

std::string Network::versioned(std::string_view game) const {
    return std::format("{}@{}", game, m_version);
}

bool Network::relayed(PeerId peer) const {
    if (m_relay == nullptr) {
        return false;
    }
    const PeerId inner = m_reconnecting != nullptr ? m_reconnecting->inner_peer(peer) : peer;
    return inner != 0 && m_relay->relayed(inner);
}

bool Network::direct(PeerId peer) const {
    if (m_relay == nullptr) {
        return false;
    }
    const PeerId inner = m_reconnecting != nullptr ? m_reconnecting->inner_peer(peer) : peer;
    return inner != 0 && m_relay->direct(inner);
}

void Network::admit(PeerId peer) {
    if (m_gate == nullptr) {
        return;
    }
    PeerId inner = m_reconnecting != nullptr ? m_reconnecting->inner_peer(peer) : peer;
    if (inner != 0 && m_relay != nullptr && m_relay->relayed(inner)) {
        // Through the relay, the gate never saw it; directly, it is the gate's peer below.
        inner = m_relay->direct_peer(inner);
    }
    if (inner != 0) {
        m_gate->admit(inner);
    }
}

bool Network::waiting(PeerId peer) const {
    return m_reconnecting != nullptr && m_reconnecting->waiting(peer);
}

double Network::seconds_left(PeerId peer) const {
    return m_reconnecting != nullptr ? m_reconnecting->seconds_left(peer) : 0.0;
}

void Network::interrupt(double seconds) {
    if (m_reconnecting != nullptr) {
        m_reconnecting->interrupt(seconds);
    }
}

void Network::set_relay_ticket(std::string ticket) {
    if (m_relay != nullptr) {
        m_relay->set_ticket(std::move(ticket));
    }
}

void Network::use_relay(std::string address, std::uint16_t port) {
    if (m_relay == nullptr || address.empty() || port == 0) {
        return;
    }
    RelaySettings settings = m_relay->settings();
    settings.address = std::move(address);
    settings.port = port;
    m_relay->set_settings(std::move(settings));
}

std::string Network::relay_room() const {
    return m_relay != nullptr ? m_relay->room() : std::string();
}

std::string Network::relay_problem() const {
    return m_relay != nullptr ? m_relay->problem() : std::string();
}

std::string Network::key() const {
    return m_encryption != nullptr ? key_text(m_encryption->public_key()) : std::string{};
}

core::Result<void> Network::set_server_key(std::string_view key) {
    if (key.empty()) {
        return {};
    }
    const std::optional<net_crypto::Key> parsed = parse_key(key);
    if (!parsed.has_value()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A server's key is 64 hexadecimal digits"};
    }
    if (m_encryption == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "This network doesn't encrypt, so it can't check a server's key"};
    }
    m_encryption->set_server_key(parsed);
    return {};
}

core::Result<void> Network::ready() const {
    if (m_backend == nullptr) {
        return core::Error{core::ErrorCode::NotFound, "This project has no network module"};
    }
    return {};
}

core::Result<void> Network::host(const HostDesc& desc) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable;
    }
    HostDesc versioned_desc = desc;
    versioned_desc.game = versioned(desc.game);
    if (core::Result<void> hosting = m_backend->host(versioned_desc); !hosting.has_value()) {
        return hosting;
    }
    m_hosting = true;
    if (m_encryption != nullptr) {
        DREAM_LOG_INFO("Hosting on port {}; this host's key is {}", m_backend->port(), key());
    } else {
        DREAM_LOG_INFO("Hosting on port {}", m_backend->port());
    }
    return {};
}

core::Result<PeerId> Network::connect(const ConnectDesc& desc) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable.error();
    }
    DREAM_LOG_INFO("Connecting to {} on port {}", desc.address, desc.port);
    ConnectDesc versioned_desc = desc;
    versioned_desc.game = versioned(desc.game);
    return m_backend->connect(versioned_desc);
}

core::Result<void> Network::search(const SearchDesc& desc) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable;
    }
    SearchDesc versioned_desc = desc;
    versioned_desc.game = versioned(desc.game);
    return m_backend->search(versioned_desc);
}

core::Result<void> Network::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                 std::span<const std::byte> data) {
    if (core::Result<void> usable = ready(); !usable.has_value()) {
        return usable;
    }
    return m_backend->send(peer, channel, delivery, data);
}

void Network::send_to_all(std::uint8_t channel, Delivery delivery,
                          std::span<const std::byte> data) {
    for (const PeerId peer : m_peers) {
        if (const core::Result<void> sent = send(peer, channel, delivery, data);
            !sent.has_value()) {
            DREAM_LOG_WARNING("A message to peer {} wasn't sent: {}", peer, sent.error().message);
        }
    }
}

void Network::disconnect(PeerId peer) {
    if (m_backend != nullptr) {
        m_backend->disconnect(peer);
    }
}

void Network::close() {
    if (m_backend != nullptr) {
        m_backend->close();
    }
    m_events.clear();
    m_changes.clear();
    m_peers.clear();
    m_hosting = false;
    m_allowances.clear();
}

void Network::update() {
    m_events.clear();
    if (m_backend == nullptr) {
        return;
    }
    const double time = now();
    m_stalled_seconds = m_last_update.has_value() && time - *m_last_update > k_stall_seconds
                            ? time - *m_last_update
                            : 0.0;
    m_last_update = time;
    if (m_stalled_seconds > 0.0) {
        if (m_hosting || !m_peers.empty()) {
            DREAM_LOG_INFO("The network wasn't updated for {:.1f} seconds", m_stalled_seconds);
        }
        m_allowances.clear();
    }
    m_backend->poll(m_events);
    m_changes.clear();
    if (m_reconnecting != nullptr) {
        m_changes = m_reconnecting->take_changes();
        for (const Change& change : m_changes) {
            if (change.kind == Change::Kind::Back) {
                // What it sends again after a drop comes at once: a fresh allowance.
                m_allowances.erase(change.peer);
                // Its new connection finished connecting when it showed its session's token.
                if (m_admission == Admission::OnConnected) {
                    admit(change.peer);
                }
            }
        }
    }
    for (const Event& event : m_events) {
        if (event.kind == Event::Kind::Connected) {
            DREAM_LOG_INFO("Peer {} connected", event.peer);
            m_peers.push_back(event.peer);
            if (m_admission == Admission::OnConnected) {
                admit(event.peer);
            }
        } else if (event.kind == Event::Kind::Disconnected) {
            DREAM_LOG_INFO("Peer {} disconnected", event.peer);
            std::erase(m_peers, event.peer);
            m_allowances.erase(event.peer);
        }
    }
    if (m_hosting) {
        std::erase_if(m_events, [this](const Event& event) {
            return event.kind == Event::Kind::Received && !allowed(event.peer, event.data.size());
        });
    }
}

double Network::now() const {
    if (m_clock) {
        return m_clock();
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool Network::allowed(PeerId peer, std::size_t size) {
    const double time = now();
    auto [found, added] = m_allowances.try_emplace(peer);
    Allowance& allowance = found->second;
    if (added) {
        allowance.messages = m_limits.messages_per_second;
        allowance.bytes = m_limits.bytes_per_second;
        allowance.updated = time;
        allowance.reported.fill(-1.0e9);
    } else if (time > allowance.updated) {
        const double seconds = time - allowance.updated;
        allowance.messages = std::min(m_limits.messages_per_second,
                                      allowance.messages + seconds * m_limits.messages_per_second);
        allowance.bytes =
            std::min(m_limits.bytes_per_second, allowance.bytes + seconds * m_limits.bytes_per_second);
        allowance.updated = time;
    }
    if (m_limits.largest_message > 0 && size > m_limits.largest_message) {
        refuse(peer, allowance, anti_cheat::Kind::MessageTooLarge, time, size);
        return false;
    }
    if (m_limits.messages_per_second > 0.0) {
        if (allowance.messages < 1.0) {
            refuse(peer, allowance, anti_cheat::Kind::TooManyMessages, time, size);
            return false;
        }
    }
    if (m_limits.bytes_per_second > 0.0) {
        if (allowance.bytes < static_cast<double>(size)) {
            refuse(peer, allowance, anti_cheat::Kind::TooManyBytes, time, size);
            return false;
        }
        allowance.bytes -= static_cast<double>(size);
    }
    if (m_limits.messages_per_second > 0.0) {
        allowance.messages -= 1.0;
    }
    return true;
}

void Network::refuse(PeerId peer, Allowance& allowance, anti_cheat::Kind kind, double time,
                     std::size_t size) {
    ++m_refused;
    const auto index = static_cast<std::size_t>(kind);
    ++allowance.unreported[index];
    if (time - allowance.reported[index] < 1.0) {
        return;
    }
    const std::uint32_t count = std::exchange(allowance.unreported[index], 0);
    allowance.reported[index] = time;
    const std::string detail =
        kind == anti_cheat::Kind::MessageTooLarge
            ? std::format("a message of {} bytes, over the limit of {}", size,
                          m_limits.largest_message)
            : std::format("{} messages over the network's limits", count);
    DREAM_LOG_WARNING("Peer {}: {}", peer, detail);
    if (on_report) {
        on_report(anti_cheat::Report{.player = peer, .kind = kind, .count = count, .detail = detail});
    }
}

PeerStats Network::stats(PeerId peer) const {
    return m_backend != nullptr ? m_backend->stats(peer) : PeerStats{};
}

std::uint16_t Network::port() const {
    return m_backend != nullptr ? m_backend->port() : 0;
}

} // namespace dream::runtime
