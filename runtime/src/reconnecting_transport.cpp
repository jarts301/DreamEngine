#include "dream/runtime/reconnecting_transport.h"

#include "dream/core/log.h"
#include "dream/core/version.h"
#include "dream/runtime/encrypted_transport.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <limits>
#include <random>
#include <string_view>
#include <utility>

namespace dream::runtime {

using net_transport::ConnectDesc;
using net_transport::Delivery;
using net_transport::Event;
using net_transport::HostDesc;
using net_transport::PeerId;
using net_transport::PeerStats;
using net_transport::SearchDesc;
using net_transport::TransportBackend;

namespace {

// A channel's confirmations at most: a transport has at most 16 channels.
constexpr std::size_t k_most_channels = 16;
// Messages kept from before a host's welcome, at most.
constexpr std::size_t k_most_early = 512;
// How often each end confirms what it received, at most.
constexpr double k_confirm_seconds = 0.25;

class Writer {
public:
    explicit Writer(std::uint8_t kind) {
        m_bytes.push_back(static_cast<std::byte>(kind));
    }
    Writer& u8(std::uint8_t value) {
        m_bytes.push_back(static_cast<std::byte>(value));
        return *this;
    }
    Writer& number(std::uint64_t value) {
        while (value >= 0x80) {
            m_bytes.push_back(static_cast<std::byte>((value & 0x7f) | 0x80));
            value >>= 7;
        }
        m_bytes.push_back(static_cast<std::byte>(value));
        return *this;
    }
    Writer& raw(std::span<const std::byte> bytes) {
        m_bytes.insert(m_bytes.end(), bytes.begin(), bytes.end());
        return *this;
    }
    Writer& text(std::string_view value) {
        const std::size_t size = std::min(value.size(), std::size_t{255});
        u8(static_cast<std::uint8_t>(size));
        const auto* data = reinterpret_cast<const std::byte*>(value.data());
        m_bytes.insert(m_bytes.end(), data, data + size);
        return *this;
    }
    Writer& confirmations(const std::map<std::uint8_t, std::uint64_t>& received) {
        u8(static_cast<std::uint8_t>(received.size()));
        for (const auto& [channel, number_received] : received) {
            u8(channel);
            number(number_received);
        }
        return *this;
    }
    [[nodiscard]] std::vector<std::byte>& bytes() {
        return m_bytes;
    }

private:
    std::vector<std::byte> m_bytes;
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> data) : m_data(data) {}

    std::uint8_t u8() {
        if (m_at >= m_data.size()) {
            m_ok = false;
            return 0;
        }
        return static_cast<std::uint8_t>(m_data[m_at++]);
    }
    std::uint64_t number() {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const std::uint8_t byte = u8();
            value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
            if ((byte & 0x80) == 0) {
                return value;
            }
        }
        m_ok = false;
        return 0;
    }
    template <std::size_t N>
    std::array<std::byte, N> fixed() {
        std::array<std::byte, N> out{};
        if (m_data.size() - std::min(m_at, m_data.size()) < N) {
            m_ok = false;
            m_at = m_data.size();
            return out;
        }
        std::copy_n(m_data.begin() + static_cast<std::ptrdiff_t>(m_at), N, out.begin());
        m_at += N;
        return out;
    }
    // At most `longest` bytes of text; empty, and not ok, when longer or cut off.
    std::string text(std::size_t longest) {
        const std::size_t size = u8();
        if (!m_ok || size > longest || m_data.size() - std::min(m_at, m_data.size()) < size) {
            m_ok = false;
            return {};
        }
        std::string value(reinterpret_cast<const char*>(m_data.data() + m_at), size);
        m_at += size;
        return value;
    }
    // Up to 16 channels' confirmations; nothing when they're broken.
    std::optional<std::map<std::uint8_t, std::uint64_t>> confirmations() {
        const std::uint8_t count = u8();
        if (count > k_most_channels) {
            m_ok = false;
            return std::nullopt;
        }
        std::map<std::uint8_t, std::uint64_t> confirmed;
        for (std::uint8_t i = 0; i < count && m_ok; ++i) {
            const std::uint8_t channel = u8();
            confirmed[channel] = number();
        }
        if (!m_ok) {
            return std::nullopt;
        }
        return confirmed;
    }
    [[nodiscard]] std::span<const std::byte> rest() {
        const std::size_t at = std::min(m_at, m_data.size());
        m_at = m_data.size();
        return m_data.subspan(at);
    }
    [[nodiscard]] bool ok() const {
        return m_ok;
    }
    [[nodiscard]] bool done() const {
        return m_ok && m_at == m_data.size();
    }

private:
    std::span<const std::byte> m_data;
    std::size_t m_at = 0;
    bool m_ok = true;
};

} // namespace

core::Result<ReconnectSettings> ReconnectSettings::read(const core::Config& config) {
    ReconnectSettings settings;
    if (config.contains("network.reconnect.enabled")) {
        const std::optional<bool> enabled = config.get_bool("network.reconnect.enabled");
        if (!enabled.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'network.reconnect.enabled' must be true or false"};
        }
        settings.enabled = *enabled;
    }
    for (const auto& [key, field, least, most] :
         {std::tuple{std::string_view("network.reconnect.grace_seconds"), &settings.grace_seconds,
                     0.0, 3600.0},
          std::tuple{std::string_view("network.reconnect.silence_seconds"),
                     &settings.silence_seconds, 0.5, 60.0},
          std::tuple{std::string_view("network.reconnect.retry_seconds"), &settings.retry_seconds,
                     0.1, 60.0}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || *value < least || *value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from {} to {}", key, least, most)};
        }
        *field = *value;
    }
    if (config.contains("network.reconnect.most_unconfirmed")) {
        const std::optional<std::int64_t> value =
            config.get_int("network.reconnect.most_unconfirmed");
        if (!value.has_value() || *value < 1024 || *value > 256 * 1024 * 1024) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'network.reconnect.most_unconfirmed' must be from 1024 to "
                               "268435456 bytes"};
        }
        settings.most_unconfirmed = static_cast<std::size_t>(*value);
    }
    return settings;
}

ReconnectingTransport::ReconnectingTransport(std::unique_ptr<TransportBackend> inner,
                                             ReconnectSettings settings,
                                             EncryptedTransport* encryption, Clock clock)
    : m_inner(std::move(inner)), m_settings(settings), m_encryption(encryption),
      m_clock(std::move(clock)) {}

ReconnectingTransport::~ReconnectingTransport() = default;

double ReconnectingTransport::now() const {
    if (m_clock) {
        return m_clock();
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Every bit comes from the system's own randomness, never from a generator started from a seed
// (ADR 0139).
ReconnectingTransport::Token ReconnectingTransport::new_token() {
    std::random_device random;
    Token token{};
    while (std::ranges::all_of(token, [](std::byte b) { return b == std::byte{0}; })) {
        for (std::size_t i = 0; i < token.size(); i += 4) {
            const std::uint32_t bits = random();
            for (std::size_t j = 0; j < 4 && i + j < token.size(); ++j) {
                token[i + j] = static_cast<std::byte>(bits >> (8 * j));
            }
        }
    }
    return token;
}

bool ReconnectingTransport::available() const {
    return m_inner->available();
}

core::Result<void> ReconnectingTransport::host(const HostDesc& desc) {
    HostDesc inner = desc;
    inner.max_peers = desc.max_peers * 2;
    if (core::Result<void> hosting = m_inner->host(inner); !hosting.has_value()) {
        return hosting;
    }
    m_hosting = true;
    m_max_players = desc.max_peers;
    m_hosted = std::move(inner);
    m_reopen_at.reset();
    return {};
}

void ReconnectingTransport::reopen() {
    // The same port as before, also when the system chose it: players connect to it again.
    if (const std::uint16_t port = m_inner->port(); port != 0) {
        m_hosted.port = port;
    }
    m_inner->close();
    m_by_inner.clear();
    m_pending.clear();
    for (auto& [id, session] : m_sessions) {
        if (session.inner == 0) {
            continue;
        }
        session.inner = 0;
        if (!session.reported) {
            session.leaving = true; // A first try to another host: it failed.
        } else if (!session.leaving) {
            away(id, session);
        }
    }
    if (const core::Result<void> hosting = m_inner->host(m_hosted); !hosting.has_value()) {
        DREAM_LOG_WARNING("Hosting didn't start again, and is tried again: {}",
                          hosting.error().message);
        m_reopen_at = now() + m_settings.retry_seconds;
        return;
    }
    m_reopen_at.reset();
}

core::Result<PeerId> ReconnectingTransport::connect(const ConnectDesc& desc) {
    core::Result<PeerId> inner = m_inner->connect(desc);
    if (!inner.has_value()) {
        return inner.error();
    }
    const PeerId id = m_next++;
    Session& session = m_sessions[id];
    session.inner = inner.value();
    session.desc = desc;
    session.try_since = now();
    m_by_inner[inner.value()] = id;
    return id;
}

core::Result<void> ReconnectingTransport::search(const SearchDesc& desc) {
    return m_inner->search(desc);
}

core::Result<void> ReconnectingTransport::send(PeerId peer, std::uint8_t channel,
                                               Delivery delivery,
                                               std::span<const std::byte> data) {
    const auto found = m_sessions.find(peer);
    if (found == m_sessions.end() || !found->second.reported || found->second.leaving) {
        return core::Error{core::ErrorCode::NotFound, std::format("Peer {} isn't connected", peer)};
    }
    Session& session = found->second;
    const bool linked = session.inner != 0 && (session.hosting || session.welcomed);
    if (delivery == Delivery::Unreliable) {
        if (!linked) {
            return {};
        }
        session.sent_at = now();
        return m_inner->send(session.inner, channel, delivery,
                             Writer(static_cast<std::uint8_t>(Kind::Unreliable)).raw(data).bytes());
    }
    const std::uint64_t number = session.sent[channel] + 1;
    Writer framed(static_cast<std::uint8_t>(Kind::Reliable));
    framed.number(number).raw(data);
    if (linked) {
        if (core::Result<void> sent = m_inner->send(session.inner, channel, delivery, framed.bytes());
            !sent.has_value()) {
            // A channel the connection doesn't have is the game's mistake: not kept. Anything else
            // is a connection going, whose drop is heard next: kept, and sent on its return.
            if (sent.error().code == core::ErrorCode::InvalidArgument) {
                return sent;
            }
        } else {
            session.sent_at = now();
        }
    }
    session.sent[channel] = number;
    session.unconfirmed_bytes += framed.bytes().size();
    session.unconfirmed.push_back(Kept{channel, number, std::move(framed.bytes())});
    if (session.unconfirmed_bytes > m_settings.most_unconfirmed) {
        DREAM_LOG_WARNING("Peer {} confirmed none of the last {} bytes sent to it, so it is let go",
                          peer, session.unconfirmed_bytes);
        if (session.inner != 0) {
            m_inner->disconnect(session.inner);
            detach(session);
        }
        session.leaving = true;
    }
    return {};
}

void ReconnectingTransport::send_control(PeerId inner, std::span<const std::byte> data,
                                         Delivery delivery) {
    (void)m_inner->send(inner, 0, delivery, data);
    if (const auto id = m_by_inner.find(inner); id != m_by_inner.end()) {
        m_sessions[id->second].sent_at = now();
    }
}

void ReconnectingTransport::disconnect(PeerId peer) {
    const auto found = m_sessions.find(peer);
    if (found == m_sessions.end()) {
        return;
    }
    Session& session = found->second;
    session.leaving = true;
    if (session.inner != 0) {
        if (session.hosting || session.welcomed) {
            send_control(session.inner, Writer(static_cast<std::uint8_t>(Kind::Bye)).bytes());
        }
        // Disconnected follows from the transport, after the goodbye.
        m_inner->disconnect(session.inner);
    }
}

void ReconnectingTransport::close() {
    for (auto& [id, session] : m_sessions) {
        if (session.inner != 0 && (session.hosting || session.welcomed)) {
            send_control(session.inner, Writer(static_cast<std::uint8_t>(Kind::Bye)).bytes());
        }
    }
    m_inner->close();
    m_sessions.clear();
    m_by_inner.clear();
    m_pending.clear();
    m_queued.clear();
    m_changes.clear();
    m_hosting = false;
    m_reopen_at.reset();
}

void ReconnectingTransport::poll(std::vector<Event>& events) {
    const double time = now();
    if (m_last_poll.has_value() && time - *m_last_poll > m_settings.silence_seconds) {
        // This end was stopped: what it hears now may be old, so a player's end connects again
        // at once rather than after another silence. What the host sent meanwhile is sent again.
        for (auto& [id, session] : m_sessions) {
            if (!session.hosting && !session.leaving && session.reported && session.inner != 0) {
                DREAM_LOG_INFO("This device was stopped for {:.1f} seconds: connecting again",
                               time - *m_last_poll);
                m_inner->disconnect(session.inner);
                detach(session);
                away(id, session);
            }
        }
        // A host opens its port again. Its old connections, dead without a word, and what waits
        // in its socket from tries the players gave up would fill its places for seconds, and
        // turn away the tries that count; and a phone may have closed the socket. A relay keeps
        // the room of a host that was stopped, which the transport under this takes back.
        if (m_hosting && m_hosted.address != "relay") {
            DREAM_LOG_INFO("This host was stopped for {:.1f} seconds: hosting again",
                           time - *m_last_poll);
            m_reopen_at = time;
        }
    }
    if (m_reopen_at.has_value() && time >= *m_reopen_at) {
        reopen();
    }
    m_last_poll = time;
    m_raw.clear();
    m_inner->poll(m_raw);
    for (Event& event : m_raw) {
        switch (event.kind) {
        case Event::Kind::Found:
            events.push_back(std::move(event));
            break;
        case Event::Kind::Connected:
            on_connected(event);
            break;
        case Event::Kind::Disconnected:
            on_disconnected(event.peer, events);
            break;
        case Event::Kind::Received:
            on_received(event, events);
            break;
        }
    }
    tick(events);
}

void ReconnectingTransport::on_connected(Event& event) {
    const double time = now();
    if (time < m_blocked_until) {
        m_inner->disconnect(event.peer);
        return;
    }
    if (const auto id = m_by_inner.find(event.peer); id != m_by_inner.end()) {
        // A player's end reached its host: say who it is.
        Session& session = m_sessions[id->second];
        session.heard = time;
        if (session.address.empty()) {
            session.address = event.address;
        }
        if (m_encryption != nullptr && !session.host_key.has_value()) {
            session.host_key = m_encryption->identity_of(event.peer);
        }
        Writer hello(static_cast<std::uint8_t>(Kind::Hello));
        hello.u8(k_version);
        const Token none{};
        hello.raw(session.reported ? std::span<const std::byte>(session.token)
                                   : std::span<const std::byte>(none));
        hello.confirmations(session.received);
        hello.text(m_game_version);
        send_control(event.peer, hello.bytes());
        return;
    }
    if (m_hosting) {
        m_pending[event.peer] = {time, event.address};
    }
}

void ReconnectingTransport::on_disconnected(PeerId inner, std::vector<Event>& events) {
    m_pending.erase(inner);
    const auto id = m_by_inner.find(inner);
    if (id == m_by_inner.end()) {
        return;
    }
    const PeerId peer = id->second;
    Session& session = m_sessions[peer];
    detach(session);
    if (session.leaving || !session.reported || m_settings.grace_seconds <= 0.0) {
        end(peer, events);
        return;
    }
    if (session.waiting && !session.hosting) {
        // A try that failed.
        session.next_try = now() + m_settings.retry_seconds;
        return;
    }
    away(peer, session);
}

void ReconnectingTransport::on_received(Event& event, std::vector<Event>& events) {
    if (const auto pending = m_pending.find(event.peer); pending != m_pending.end()) {
        if (!event.data.empty() && event.data[0] == static_cast<std::byte>(Kind::Hello)) {
            on_hello(event.peer, event.data, events);
        } else {
            ++m_refused;
            m_inner->disconnect(event.peer);
            m_pending.erase(pending);
        }
        return;
    }
    const auto id = m_by_inner.find(event.peer);
    if (id == m_by_inner.end()) {
        return;
    }
    const PeerId peer = id->second;
    on_message(peer, m_sessions[peer], event, events);
}

void ReconnectingTransport::on_hello(PeerId inner, std::span<const std::byte> data,
                                     std::vector<Event>& events) {
    const auto pending = m_pending.find(inner);
    const std::string address = pending->second.second;
    m_pending.erase(pending);
    Reader reader(data);
    (void)reader.u8();
    const std::uint8_t version = reader.u8();
    // Told why, before anything else is read: the rest of an older hello may differ.
    const auto turn_away = [&] {
        send_control(inner, Writer(static_cast<std::uint8_t>(Kind::Refused))
                                .u8(k_version)
                                .text(m_game_version)
                                .bytes());
        m_inner->disconnect(inner);
    };
    if (reader.ok() && version != k_version) {
        DREAM_LOG_WARNING("A player's network speaks version {} and this one {}: turned away",
                          version, k_version);
        turn_away();
        return;
    }
    const Token token = reader.fixed<k_token_size>();
    const std::optional<std::map<std::uint8_t, std::uint64_t>> confirmed = reader.confirmations();
    const std::string game_version = reader.text(k_longest_game_version);
    if (!reader.done() || !confirmed.has_value()) {
        ++m_refused;
        m_inner->disconnect(inner);
        return;
    }
    if (game_version != m_game_version) {
        DREAM_LOG_INFO("A player of version {} was turned away: this match plays version {}",
                       game_version.empty() ? std::string_view("(none)") : game_version,
                       m_game_version.empty() ? std::string_view("(none)") : m_game_version);
        turn_away();
        return;
    }
    const double time = now();
    if (std::ranges::all_of(token, [](std::byte b) { return b == std::byte{0}; })) {
        // Players who dropped keep their places.
        const auto players = std::ranges::count_if(
            m_sessions, [](const auto& entry) { return entry.second.hosting && !entry.second.leaving; });
        if (static_cast<std::uint64_t>(players) >= m_max_players) {
            DREAM_LOG_INFO("A player was turned away: {} players are here", players);
            m_inner->disconnect(inner);
            return;
        }
        const PeerId peer = m_next++;
        Session& session = m_sessions[peer];
        session.hosting = true;
        session.reported = true;
        session.inner = inner;
        session.token = new_token();
        session.address = address;
        session.heard = time;
        m_by_inner[inner] = peer;
        send_control(inner, Writer(static_cast<std::uint8_t>(Kind::Welcome))
                                .u8(k_version)
                                .raw(session.token)
                                .u8(0)
                                .confirmations({})
                                .bytes());
        events.push_back(Event{.kind = Event::Kind::Connected, .peer = peer, .address = address});
        return;
    }
    const auto found = std::ranges::find_if(m_sessions, [&token](const auto& entry) {
        return entry.second.hosting && !entry.second.leaving && entry.second.token == token;
    });
    if (found == m_sessions.end()) {
        send_control(inner, Writer(static_cast<std::uint8_t>(Kind::Unknown)).bytes());
        m_inner->disconnect(inner);
        return;
    }
    const PeerId peer = found->first;
    Session& session = found->second;
    if (session.inner != 0) {
        // The player noticed the drop first: the old connection is no use.
        m_inner->disconnect(session.inner);
        detach(session);
    }
    session.inner = inner;
    session.heard = time;
    if (!address.empty()) {
        session.address = address;
    }
    m_by_inner[inner] = peer;
    send_control(inner, Writer(static_cast<std::uint8_t>(Kind::Welcome))
                            .u8(k_version)
                            .raw(session.token)
                            .u8(1)
                            .confirmations(session.received)
                            .bytes());
    confirm(session, *confirmed);
    send_again(session);
    back(peer, session);
}

void ReconnectingTransport::on_message(PeerId id, Session& session, Event& event,
                                       std::vector<Event>& events) {
    session.heard = now();
    if (event.data.empty()) {
        ++m_refused;
        return;
    }
    const auto kind = static_cast<Kind>(event.data[0]);
    if (!session.hosting && !session.welcomed) {
        switch (kind) {
        case Kind::Welcome:
            on_welcome(id, session, event.data, events);
            return;
        case Kind::Refused:
            on_refused(event.data);
            session.leaving = true;
            m_inner->disconnect(session.inner);
            detach(session);
            end(id, events);
            return;
        case Kind::Unknown:
            DREAM_LOG_INFO("The host no longer knows this player: the wait ran out");
            session.leaving = true;
            m_inner->disconnect(session.inner);
            detach(session);
            end(id, events);
            return;
        case Kind::Reliable:
        case Kind::Unreliable:
            if (session.early.size() < k_most_early) {
                session.early.push_back(std::move(event));
            }
            return;
        default:
            return;
        }
    }
    if (session.hosting && session.waiting) {
        // Quiet for a while, but not gone.
        back(id, session);
    }
    Reader reader(event.data);
    (void)reader.u8();
    switch (kind) {
    case Kind::Reliable: {
        const std::uint64_t number = reader.number();
        if (!reader.ok()) {
            ++m_refused;
            return;
        }
        std::uint64_t& received = session.received[event.channel];
        if (number <= received) {
            return; // Sent again, after a drop: it came already.
        }
        if (number != received + 1) {
            ++m_refused;
            return;
        }
        received = number;
        session.confirm_due = true;
        const std::span<const std::byte> payload = reader.rest();
        events.push_back(Event{.kind = Event::Kind::Received,
                               .peer = id,
                               .channel = event.channel,
                               .delivery = Delivery::Reliable,
                               .data = {payload.begin(), payload.end()}});
        return;
    }
    case Kind::Unreliable: {
        const std::span<const std::byte> payload = reader.rest();
        events.push_back(Event{.kind = Event::Kind::Received,
                               .peer = id,
                               .channel = event.channel,
                               .delivery = Delivery::Unreliable,
                               .data = {payload.begin(), payload.end()}});
        return;
    }
    case Kind::Confirm: {
        const std::optional<std::map<std::uint8_t, std::uint64_t>> confirmed = reader.confirmations();
        if (!reader.done() || !confirmed.has_value()) {
            ++m_refused;
            return;
        }
        confirm(session, *confirmed);
        return;
    }
    case Kind::Bye:
        session.leaving = true;
        m_inner->disconnect(session.inner);
        detach(session);
        end(id, events);
        return;
    default:
        ++m_refused;
        return;
    }
}

void ReconnectingTransport::on_refused(std::span<const std::byte> data) {
    Reader reader(data);
    (void)reader.u8();
    const std::uint8_t version = reader.u8();
    const std::string host_version = reader.text(k_longest_game_version);
    if (!reader.ok()) {
        m_problem = "The host turned this player away";
    } else if (version != k_version) {
        m_problem = std::format(
            "The host's network is version {} and this game's {}: {}", version, k_version,
            version > k_version ? "update this game" : "the host needs an update");
    } else {
        const int order = core::compare_versions(m_game_version, host_version);
        m_problem =
            std::format("The host plays version {} and this game is version {}: {}",
                        host_version.empty() ? std::string_view("(none)") : host_version,
                        m_game_version.empty() ? std::string_view("(none)") : m_game_version,
                        order < 0 ? "update this game" : "the host needs an update");
    }
    DREAM_LOG_WARNING("{}", m_problem);
}

void ReconnectingTransport::set_game_version(std::string version) {
    if (version.size() > k_longest_game_version) {
        version.resize(k_longest_game_version);
    }
    m_game_version = std::move(version);
}

void ReconnectingTransport::on_welcome(PeerId id, Session& session,
                                       std::span<const std::byte> data,
                                       std::vector<Event>& events) {
    Reader reader(data);
    (void)reader.u8();
    const std::uint8_t version = reader.u8();
    const Token token = reader.fixed<k_token_size>();
    const std::uint8_t came_back = reader.u8();
    const std::optional<std::map<std::uint8_t, std::uint64_t>> confirmed = reader.confirmations();
    if (!reader.done() || !confirmed.has_value() || version != k_version ||
        std::ranges::all_of(token, [](std::byte b) { return b == std::byte{0}; })) {
        ++m_refused;
        session.leaving = true;
        m_inner->disconnect(session.inner);
        detach(session);
        end(id, events);
        return;
    }
    if (!session.reported) {
        session.token = token;
        session.welcomed = true;
        session.reported = true;
        events.push_back(Event{.kind = Event::Kind::Connected, .peer = id, .address = session.address});
    } else {
        if (came_back == 0 || token != session.token) {
            session.leaving = true;
            m_inner->disconnect(session.inner);
            detach(session);
            end(id, events);
            return;
        }
        session.welcomed = true;
        confirm(session, *confirmed);
        send_again(session);
        back(id, session);
    }
    std::vector<Event> early = std::move(session.early);
    session.early.clear();
    for (Event& event : early) {
        on_message(id, session, event, events);
        if (!m_sessions.contains(id)) {
            return;
        }
    }
}

void ReconnectingTransport::confirm(Session& session,
                                    const std::map<std::uint8_t, std::uint64_t>& confirmed) {
    std::erase_if(session.unconfirmed, [&](const Kept& kept) {
        const auto number = confirmed.find(kept.channel);
        if (number != confirmed.end() && kept.number <= number->second) {
            session.unconfirmed_bytes -= kept.framed.size();
            return true;
        }
        return false;
    });
}

void ReconnectingTransport::send_again(Session& session) {
    for (const Kept& kept : session.unconfirmed) {
        (void)m_inner->send(session.inner, kept.channel, Delivery::Reliable, kept.framed);
    }
    session.sent_at = now();
}

void ReconnectingTransport::away(PeerId id, Session& session) {
    const double time = now();
    session.welcomed = false;
    session.early.clear();
    if (!session.waiting) {
        session.waiting = true;
        session.away_since = time;
        m_changes.push_back(Change{Change::Kind::Waiting, id});
        DREAM_LOG_INFO("Peer {} dropped: waiting up to {} seconds for it to come back", id,
                       m_settings.grace_seconds);
    }
    session.next_try = std::max(time, m_blocked_until);
}

void ReconnectingTransport::back(PeerId id, Session& session) {
    if (!session.waiting) {
        return;
    }
    session.waiting = false;
    ++m_returns;
    m_changes.push_back(Change{Change::Kind::Back, id});
    DREAM_LOG_INFO("Peer {} came back after {:.1f} seconds", id, now() - session.away_since);
}

void ReconnectingTransport::end(PeerId id, std::vector<Event>& events) {
    const auto found = m_sessions.find(id);
    if (found == m_sessions.end()) {
        return;
    }
    Session& session = found->second;
    if (session.inner != 0) {
        m_inner->disconnect(session.inner);
        detach(session);
    }
    if (session.reported || !session.hosting) {
        events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = id});
    }
    m_sessions.erase(found);
}

void ReconnectingTransport::detach(Session& session) {
    if (session.inner != 0) {
        m_by_inner.erase(session.inner);
        session.inner = 0;
    }
}

void ReconnectingTransport::try_again(PeerId id, Session& session) {
    const double time = now();
    session.try_since = time;
    session.welcomed = false;
    core::Result<PeerId> inner =
        m_encryption != nullptr ? m_encryption->connect_expecting(session.desc, session.host_key)
                                : m_inner->connect(session.desc);
    if (!inner.has_value()) {
        session.next_try = time + m_settings.retry_seconds;
        return;
    }
    session.inner = inner.value();
    m_by_inner[inner.value()] = id;
}

void ReconnectingTransport::tick(std::vector<Event>& events) {
    const double time = now();
    for (auto pending = m_pending.begin(); pending != m_pending.end();) {
        if (time - pending->second.first > k_hello_seconds) {
            m_inner->disconnect(pending->first);
            pending = m_pending.erase(pending);
        } else {
            ++pending;
        }
    }
    std::vector<PeerId> ending;
    for (auto& [id, session] : m_sessions) {
        if (session.leaving) {
            if (session.inner == 0) {
                ending.push_back(id);
            }
            continue;
        }
        if (session.waiting && time - session.away_since > m_settings.grace_seconds) {
            DREAM_LOG_INFO("Peer {} didn't come back in {} seconds", id, m_settings.grace_seconds);
            ending.push_back(id);
            continue;
        }
        const bool linked = session.inner != 0 && (session.hosting || session.welcomed);
        if (linked) {
            if (time - session.heard > m_settings.silence_seconds) {
                if (session.hosting) {
                    if (!session.waiting) {
                        session.waiting = true;
                        session.away_since = time;
                        m_changes.push_back(Change{Change::Kind::Waiting, id});
                        DREAM_LOG_INFO("Peer {} went quiet: waiting up to {} seconds", id,
                                       m_settings.grace_seconds);
                    }
                } else {
                    // Connect again: the old connection may be on a network this device left.
                    m_inner->disconnect(session.inner);
                    detach(session);
                    away(id, session);
                }
                continue;
            }
            const bool confirm = session.confirm_due && time - session.confirmed_at >= k_confirm_seconds;
            const bool keep_alive = time - session.sent_at >= m_settings.silence_seconds / 4.0;
            if (confirm || keep_alive) {
                send_control(session.inner,
                             Writer(static_cast<std::uint8_t>(Kind::Confirm))
                                 .confirmations(session.received)
                                 .bytes(),
                             Delivery::Unreliable);
                session.confirm_due = false;
                session.confirmed_at = time;
            }
            continue;
        }
        if (session.hosting) {
            continue;
        }
        if (!session.reported) {
            if (time - session.try_since > k_hello_seconds) {
                DREAM_LOG_WARNING("The host at {} didn't welcome this player", session.desc.address);
                ending.push_back(id);
            }
            continue;
        }
        if (session.inner != 0) {
            if (time - session.try_since > k_try_seconds) {
                m_inner->disconnect(session.inner);
                detach(session);
                // At once: this one waited longer than between tries already.
                session.next_try = time;
            }
            continue;
        }
        if (time >= session.next_try && time >= m_blocked_until) {
            try_again(id, session);
        }
    }
    for (const PeerId id : ending) {
        end(id, events);
    }
}

PeerStats ReconnectingTransport::stats(PeerId peer) const {
    const auto found = m_sessions.find(peer);
    if (found == m_sessions.end() || found->second.inner == 0) {
        return {};
    }
    return m_inner->stats(found->second.inner);
}

std::uint16_t ReconnectingTransport::port() const {
    return m_inner->port();
}

std::vector<ReconnectingTransport::Change> ReconnectingTransport::take_changes() {
    return std::exchange(m_changes, {});
}

bool ReconnectingTransport::waiting(PeerId peer) const {
    const auto found = m_sessions.find(peer);
    return found != m_sessions.end() && found->second.waiting;
}

double ReconnectingTransport::seconds_left(PeerId peer) const {
    const auto found = m_sessions.find(peer);
    if (found == m_sessions.end() || !found->second.waiting) {
        return 0.0;
    }
    return std::max(0.0, m_settings.grace_seconds - (now() - found->second.away_since));
}

PeerId ReconnectingTransport::inner_peer(PeerId peer) const {
    const auto found = m_sessions.find(peer);
    return found != m_sessions.end() ? found->second.inner : 0;
}

void ReconnectingTransport::interrupt(double seconds) {
    const double time = now();
    m_blocked_until = time + seconds;
    DREAM_LOG_INFO("Interrupting this device's network for {} seconds", seconds);
    for (auto& [id, session] : m_sessions) {
        if (session.inner == 0) {
            continue;
        }
        m_inner->disconnect(session.inner);
        detach(session);
        if (!session.reported) {
            session.leaving = true; // A first try: it failed.
        } else if (!session.leaving) {
            away(id, session);
        }
    }
    for (const auto& [inner, pending] : m_pending) {
        m_inner->disconnect(inner);
    }
    m_pending.clear();
}

} // namespace dream::runtime
