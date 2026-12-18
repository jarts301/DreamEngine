#include "dream/runtime/relay.h"

#include "dream/core/log.h"
#include "dream/core/sha256.h"
#include "dream/core/version.h"
#include "dream/runtime/network.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <format>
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
using relay::Message;

namespace {

// Bytes for the relay's own messages.
class Out {
public:
    explicit Out(Message message) {
        u8(static_cast<std::uint8_t>(message));
    }
    Out& u8(std::uint8_t value) {
        m_bytes.push_back(static_cast<std::byte>(value));
        return *this;
    }
    Out& u16(std::uint16_t value) {
        u8(static_cast<std::uint8_t>(value >> 8));
        return u8(static_cast<std::uint8_t>(value & 0xff));
    }
    Out& u32(std::uint32_t value) {
        u16(static_cast<std::uint16_t>(value >> 16));
        return u16(static_cast<std::uint16_t>(value & 0xffff));
    }
    Out& text(std::string_view value) {
        u16(static_cast<std::uint16_t>(value.size()));
        const auto* bytes = reinterpret_cast<const std::byte*>(value.data());
        m_bytes.insert(m_bytes.end(), bytes, bytes + value.size());
        return *this;
    }
    [[nodiscard]] std::span<const std::byte> bytes() const {
        return m_bytes;
    }

private:
    std::vector<std::byte> m_bytes;
};

// Reads them, failing for good at the first thing that isn't there.
class In {
public:
    explicit In(std::span<const std::byte> data) : m_data(data) {}

    std::uint8_t u8() {
        if (m_at >= m_data.size()) {
            m_ok = false;
            return 0;
        }
        return static_cast<std::uint8_t>(m_data[m_at++]);
    }
    std::uint16_t u16() {
        const auto high = static_cast<std::uint16_t>(u8());
        return static_cast<std::uint16_t>(high << 8 | u8());
    }
    std::uint32_t u32() {
        const auto high = static_cast<std::uint32_t>(u16());
        return high << 16 | u16();
    }
    std::string text(std::size_t longest) {
        const std::size_t size = u16();
        if (!m_ok || size > longest || m_data.size() - m_at < size) {
            m_ok = false;
            return {};
        }
        std::string value(reinterpret_cast<const char*>(m_data.data() + m_at), size);
        m_at += size;
        return value;
    }
    [[nodiscard]] std::span<const std::byte> rest() const {
        return m_data.subspan(std::min(m_at, m_data.size()));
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

// Text a player may be shown: printable ASCII only.
std::string readable(std::string_view text) {
    std::string shown;
    for (const char letter : text.substr(0, relay::k_longest_reason)) {
        shown.push_back(letter >= ' ' && letter <= '~' ? letter : '?');
    }
    return shown;
}

std::string upper(std::string_view text) {
    std::string result(text);
    for (char& letter : result) {
        letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
    }
    return result;
}

} // namespace

// Tickets --------------------------------------------------------------------------------------

std::string relay::make_ticket(std::string_view player, std::int64_t expires_ms,
                               std::string_view secret) {
    const std::string signed_part = std::format("{}.{}", player, expires_ms);
    return signed_part + "." + core::hex(core::hmac_sha256(secret, signed_part));
}

bool relay::same_game(std::string_view room_game, std::string_view game) {
    const std::size_t room_at = room_game.rfind('@');
    const std::size_t at = game.rfind('@');
    if (room_at == std::string_view::npos || at == std::string_view::npos) {
        return room_game == game;
    }
    // A guest that didn't name the game, as connect() needn't, is checked by its version.
    return room_game.substr(room_at + 1) == game.substr(at + 1) &&
           (at == 0 || room_game.substr(0, room_at) == game.substr(0, at));
}

std::string relay::other_game(std::string_view room_game, std::string_view game) {
    const std::size_t room_at = room_game.rfind('@');
    const std::size_t at = game.rfind('@');
    if (room_at == std::string_view::npos || at == std::string_view::npos ||
        (at != 0 && room_game.substr(0, room_at) != game.substr(0, at))) {
        return "That room plays another game";
    }
    const std::string_view room_version = room_game.substr(room_at + 1);
    const std::string_view version = game.substr(at + 1);
    return std::format("That room plays version {} and this game is version {}: {}",
                       room_version.empty() ? std::string_view("(none)") : room_version,
                       version.empty() ? std::string_view("(none)") : version,
                       core::compare_versions(version, room_version) < 0
                           ? "update this game"
                           : "the room's host needs an update");
}

core::Result<std::string> relay::check_ticket(std::string_view ticket, std::string_view secret,
                                              std::int64_t now) {
    const auto refused = [](std::string_view why) {
        return core::Error{core::ErrorCode::InvalidArgument, std::string(why)};
    };
    const std::size_t first = ticket.find('.');
    const std::size_t second = first == std::string_view::npos ? first : ticket.find('.', first + 1);
    if (ticket.size() > k_longest_ticket || second == std::string_view::npos) {
        if (secret.empty()) {
            return std::string("a player");
        }
        return refused("The relay needs a ticket from the game's online services: sign in first");
    }
    const std::string_view player = ticket.substr(0, first);
    const std::string_view expires = ticket.substr(first + 1, second - first - 1);
    const std::string_view signature = ticket.substr(second + 1);
    const bool player_ok = !player.empty() && player.size() <= 128 &&
                           std::ranges::all_of(player, [](char c) {
                               return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                                      c == '-' || c == '_';
                           });
    const bool expires_ok = !expires.empty() && expires.size() <= 18 &&
                            std::ranges::all_of(expires, [](char c) {
                                return std::isdigit(static_cast<unsigned char>(c)) != 0;
                            });
    if (!player_ok || !expires_ok) {
        return refused("That relay ticket isn't one");
    }
    if (secret.empty()) {
        return std::string(player);
    }
    if (!core::same_in_constant_time(
            core::hex(core::hmac_sha256(secret, ticket.substr(0, second))), signature)) {
        return refused("That relay ticket isn't signed by this game's online services");
    }
    if (std::stoll(std::string(expires)) < now) {
        return refused("The relay ticket ran out: sign in again");
    }
    return std::string(player);
}

std::int64_t relay::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool relay::valid_code(std::string_view code) {
    return code.size() == k_code_length && std::ranges::all_of(code, [](char letter) {
               return k_code_letters.find(static_cast<char>(
                          std::toupper(static_cast<unsigned char>(letter)))) != std::string_view::npos;
           });
}

// Settings -------------------------------------------------------------------------------------

core::Result<RelayServerSettings> RelayServerSettings::read(const core::Config& config) {
    RelayServerSettings settings;
    settings.secret = std::string(config.get_string("relay.secret").value_or(""));
    for (const auto& [key, field, least, most] :
         {std::tuple{std::string_view("relay.max_rooms"), &settings.max_rooms, 1, 1'000'000},
          std::tuple{std::string_view("relay.max_guests"), &settings.max_guests, 1, 255}}) {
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
    if (config.contains("relay.host_grace_seconds")) {
        const std::optional<double> value = config.get_float("relay.host_grace_seconds");
        if (!value.has_value() || *value < 0.0 || *value > 600.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'relay.host_grace_seconds' must be from 0 to 600"};
        }
        settings.host_grace_seconds = *value;
    }
    if (const std::optional<std::string_view> prefix = config.get_string("relay.code_prefix");
        prefix.has_value()) {
        std::string upper(*prefix);
        for (char& c : upper) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        if (upper.size() > 2 || !std::ranges::all_of(upper, [](char c) {
                return relay::k_code_letters.find(c) != std::string_view::npos;
            })) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting 'relay.code_prefix' is up to 2 of {}", relay::k_code_letters)};
        }
        settings.code_prefix = std::move(upper);
    }
    if (config.contains("relay.hello_seconds")) {
        const std::optional<double> value = config.get_float("relay.hello_seconds");
        if (!value.has_value() || *value < 1.0 || *value > 600.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'relay.hello_seconds' must be from 1 to 600"};
        }
        settings.hello_seconds = *value;
    }
    return settings;
}

core::Result<RelaySettings> RelaySettings::read(const core::Config& config) {
    RelaySettings settings;
    settings.address = std::string(config.get_string("network.relay.address").value_or(""));
    if (config.contains("network.relay.port")) {
        const std::optional<std::int64_t> port = config.get_int("network.relay.port");
        if (!port.has_value() || *port < 1 || *port > 65535) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'network.relay.port' must be from 1 to 65535"};
        }
        settings.port = static_cast<std::uint16_t>(*port);
    }
    return settings;
}

// The relay's side -----------------------------------------------------------------------------

RelayServer::RelayServer(Network& network, RelayServerSettings settings, Clock clock,
                         std::uint64_t seed)
    : m_network(network), m_settings(std::move(settings)), m_clock(std::move(clock)),
      m_random(seed) {
    if (m_network.reconnecting() != nullptr) {
        DREAM_LOG_ERROR("The relay's own network must not reconnect, since players reach it "
                        "under their sessions: set [network.reconnect] enabled = false");
    }
    if (m_settings.secret.empty()) {
        DREAM_LOG_WARNING("The relay has no secret, so it takes anyone: set [relay] secret, as "
                          "the game's online services have it, for anything but a test");
    }
    // A player has finished connecting once it asked to host or join (ADR 0130).
    m_network.set_admission(Network::Admission::ByGame);
}

double RelayServer::now() const {
    if (m_clock) {
        return m_clock();
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void RelayServer::update() {
    for (const Event& event : m_network.events()) {
        on_event(event);
    }
    const double time = now();
    std::vector<PeerId> quiet;
    for (const auto& [peer, client] : m_clients) {
        if (client.role == Role::None && !client.refused &&
            time - client.since > m_settings.hello_seconds) {
            quiet.push_back(peer);
        }
    }
    for (const PeerId peer : quiet) {
        refuse(peer, "The relay heard nothing from this player");
    }
    for (auto room = m_rooms.begin(); room != m_rooms.end();) {
        if (room->second.host == 0 && time - room->second.away_since > m_settings.host_grace_seconds) {
            DREAM_LOG_INFO("Room {} closed: its host didn't come back", room->first);
            room = m_rooms.erase(room);
        } else {
            ++room;
        }
    }
}

RelayServer::Stats RelayServer::stats() const {
    Stats stats = m_stats;
    stats.rooms = static_cast<std::uint32_t>(m_rooms.size());
    stats.players = static_cast<std::uint32_t>(m_clients.size());
    return stats;
}

std::string RelayServer::room_of(PeerId peer) const {
    const auto client = m_clients.find(peer);
    return client != m_clients.end() && client->second.role == Role::Host ? client->second.room
                                                                          : std::string();
}

void RelayServer::on_event(const Event& event) {
    switch (event.kind) {
    case Event::Kind::Connected:
        m_clients[event.peer] = Client{.since = now()};
        break;
    case Event::Kind::Disconnected:
        left(event.peer);
        break;
    case Event::Kind::Received: {
        const auto client = m_clients.find(event.peer);
        if (client == m_clients.end() || client->second.refused) {
            break;
        }
        if (event.channel == relay::k_control_channel) {
            on_control(event.peer, client->second, event.data);
        } else if (client->second.role != Role::None) {
            on_data(event.peer, client->second, event);
        } else {
            refuse(event.peer, "Say whether to host or join first");
        }
        break;
    }
    case Event::Kind::Found:
        break;
    }
}

void RelayServer::on_control(PeerId peer, Client& client, std::span<const std::byte> data) {
    In in(data);
    const auto message = static_cast<Message>(in.u8());
    if (message == Message::Kick && client.role == Role::Host) {
        const std::uint32_t guest = in.u32();
        const auto room = m_rooms.find(client.room);
        if (in.done() && room != m_rooms.end()) {
            if (const auto found = room->second.guests.find(guest);
                found != room->second.guests.end()) {
                m_network.disconnect(found->second);
            }
        }
        return;
    }
    if ((message != Message::Host && message != Message::Join) || client.role != Role::None) {
        refuse(peer, "The relay didn't understand that");
        return;
    }
    const std::uint8_t version = in.u8();
    const std::uint8_t channels = in.u8();
    std::uint32_t max_guests = 0;
    if (message == Message::Host) {
        max_guests = in.u16();
    }
    const std::string ticket = in.text(relay::k_longest_ticket);
    std::string game;
    std::string code;
    std::string key;
    if (message == Message::Host) {
        game = in.text(relay::k_longest_game);
        if (in.ok() && !in.done()) {
            code = in.text(relay::k_code_length);
            key = in.text(relay::k_key_length);
        }
    } else {
        code = in.text(relay::k_code_length);
        game = in.text(relay::k_longest_game);
    }
    if (version != relay::k_version && in.ok()) {
        refuse(peer, std::format("This relay speaks version {} and the game {}: update one",
                                 relay::k_version, version));
        return;
    }
    if (!in.done() || channels == 0 || channels > relay::k_most_channels) {
        refuse(peer, "The relay didn't understand that");
        return;
    }
    if (!key.empty()) {
        // The room's key is its host's proof: a ticket may have run out during the drop.
        take_back(peer, client, channels, upper(code), key);
        return;
    }
    const core::Result<std::string> player =
        relay::check_ticket(ticket, m_settings.secret, relay::now_ms());
    if (!player.has_value()) {
        refuse(peer, player.error().message);
        return;
    }
    client.player = player.value();
    if (message == Message::Host) {
        open_room(peer, client, channels, max_guests, game);
    } else {
        join_room(peer, client, channels, upper(code), game);
    }
}

void RelayServer::open_room(PeerId peer, Client& client, std::uint8_t channels,
                            std::uint32_t max_guests, const std::string& game) {
    if (m_rooms.size() >= m_settings.max_rooms) {
        refuse(peer, "The relay is full: try again soon");
        return;
    }
    const std::string code = new_code();
    if (code.empty()) {
        refuse(peer, "The relay is full: try again soon");
        return;
    }
    m_rooms[code] =
        Room{.host = peer,
             .key = new_key(),
             .channels = channels,
             .max_guests = std::clamp<std::uint32_t>(max_guests, 1, m_settings.max_guests),
             .game = game};
    client.role = Role::Host;
    client.room = code;
    ++m_stats.rooms_opened;
    m_network.admit(peer);
    control(peer, Out(Message::Room).text(code).text(m_rooms[code].key).bytes());
    DREAM_LOG_INFO("Room {} opened for {}", code, client.player);
}

void RelayServer::take_back(PeerId peer, Client& client, std::uint8_t channels,
                            const std::string& code, const std::string& key) {
    const auto room = m_rooms.find(code);
    if (room == m_rooms.end() || room->second.host != 0 || channels != room->second.channels ||
        key.size() != room->second.key.size() ||
        !core::same_in_constant_time(key, room->second.key)) {
        refuse(peer, std::format("Room {} is gone: host a new one", readable(code)));
        return;
    }
    room->second.host = peer;
    client.role = Role::Host;
    client.room = code;
    client.player = "its host";
    m_network.admit(peer);
    control(peer, Out(Message::Room).text(code).text(room->second.key).bytes());
    DREAM_LOG_INFO("Room {}'s host came back after {:.1f} seconds", code,
                   now() - room->second.away_since);
}

void RelayServer::join_room(PeerId peer, Client& client, std::uint8_t channels,
                            const std::string& code, const std::string& game) {
    const auto room = m_rooms.find(code);
    if (room == m_rooms.end()) {
        refuse(peer, std::format("There is no room {} on the relay: check the code", code));
        return;
    }
    if (room->second.host == 0) {
        refuse(peer, "That room's host dropped for a moment: trying again");
        return;
    }
    if (room->second.guests.size() >= room->second.max_guests) {
        refuse(peer, "That room is full");
        return;
    }
    if (!relay::same_game(room->second.game, game)) {
        refuse(peer, relay::other_game(room->second.game, game));
        return;
    }
    if (channels != room->second.channels) {
        refuse(peer, "That room's game is another version: update the game");
        return;
    }
    const std::uint32_t guest = room->second.next_guest++;
    room->second.guests[guest] = peer;
    client.role = Role::Guest;
    client.room = code;
    client.guest = guest;
    m_network.admit(peer);
    control(room->second.host, Out(Message::GuestIn).u32(guest).bytes());
    control(peer, Out(Message::Joined).bytes());
}

void RelayServer::on_data(PeerId peer, const Client& client, const Event& event) {
    const auto room = m_rooms.find(client.room);
    if (room == m_rooms.end() || room->second.host == 0 || event.channel > room->second.channels) {
        return;
    }
    if (client.role == Role::Host) {
        In in(event.data);
        const std::uint32_t guest = in.u32();
        const auto found = room->second.guests.find(guest);
        if (!in.ok() || found == room->second.guests.end()) {
            return; // A guest that just left.
        }
        const std::span<const std::byte> payload = in.rest();
        (void)m_network.send(found->second, event.channel, event.delivery, payload);
        ++m_stats.messages;
        m_stats.bytes += payload.size();
        return;
    }
    std::vector<std::byte> forwarded(4 + event.data.size());
    for (std::size_t i = 0; i < 4; ++i) {
        forwarded[i] = static_cast<std::byte>(client.guest >> (24 - 8 * i));
    }
    std::memcpy(forwarded.data() + 4, event.data.data(), event.data.size());
    (void)m_network.send(room->second.host, event.channel, event.delivery, forwarded);
    ++m_stats.messages;
    m_stats.bytes += event.data.size();
    (void)peer;
}

void RelayServer::left(PeerId peer) {
    const auto client = m_clients.find(peer);
    if (client == m_clients.end()) {
        return;
    }
    const Client gone = client->second;
    m_clients.erase(client);
    const auto room = m_rooms.find(gone.room);
    if (room == m_rooms.end()) {
        return;
    }
    if (gone.role == Role::Host) {
        // The host is the game: its guests go with it, and come back if it does.
        for (const auto& [guest, guest_peer] : room->second.guests) {
            m_network.disconnect(guest_peer);
        }
        room->second.guests.clear();
        if (m_settings.host_grace_seconds > 0.0) {
            room->second.host = 0;
            room->second.away_since = now();
            DREAM_LOG_INFO("Room {}'s host dropped: keeping the room {} seconds", gone.room,
                           m_settings.host_grace_seconds);
        } else {
            DREAM_LOG_INFO("Room {} closed", gone.room);
            m_rooms.erase(room);
        }
    } else if (gone.role == Role::Guest) {
        room->second.guests.erase(gone.guest);
        if (room->second.host != 0) {
            control(room->second.host, Out(Message::GuestOut).u32(gone.guest).bytes());
        }
    }
}

void RelayServer::refuse(PeerId peer, std::string_view reason) {
    ++m_stats.refused;
    DREAM_LOG_INFO("Refused peer {}: {}", peer, reason);
    if (const auto client = m_clients.find(peer); client != m_clients.end()) {
        client->second.refused = true;
    }
    control(peer, Out(Message::Refused).text(readable(reason)).bytes());
    m_network.disconnect(peer);
}

void RelayServer::control(PeerId peer, std::span<const std::byte> data) {
    (void)m_network.send(peer, relay::k_control_channel, Delivery::Reliable, data);
}

std::string RelayServer::new_key() {
    std::string key;
    constexpr std::string_view digits = "0123456789abcdef";
    for (std::size_t i = 0; i < relay::k_key_length; ++i) {
        key.push_back(digits[std::uniform_int_distribution<std::size_t>(0, 15)(m_random)]);
    }
    return key;
}

std::string RelayServer::new_code() {
    for (int attempt = 0; attempt < 100; ++attempt) {
        std::string code = m_settings.code_prefix;
        while (code.size() < relay::k_code_length) {
            code.push_back(relay::k_code_letters[std::uniform_int_distribution<std::size_t>(
                0, relay::k_code_letters.size() - 1)(m_random)]);
        }
        if (!m_rooms.contains(code)) {
            return code;
        }
    }
    return {};
}

// A player's side ------------------------------------------------------------------------------

RelayTransport::RelayTransport(std::unique_ptr<TransportBackend> inner, RelaySettings settings)
    : m_inner(std::move(inner)), m_settings(std::move(settings)) {}

RelayTransport::~RelayTransport() = default;

bool RelayTransport::available() const {
    return m_inner->available();
}

core::Result<void> RelayTransport::open_link(std::uint8_t channels) {
    if (m_settings.address.empty()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "This game has no relay: set [network.relay] address"};
    }
    if (m_mode != Mode::None) {
        return core::Error{core::ErrorCode::InvalidArgument, "Already playing through the relay"};
    }
    if (channels == 0 || channels > relay::k_most_channels) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Through the relay a game has 1 to {} channels",
                                       relay::k_most_channels)};
    }
    core::Result<PeerId> link = m_inner->connect(ConnectDesc{
        .address = m_settings.address,
        .port = m_settings.port,
        .channels = static_cast<std::uint8_t>(channels + 1)});
    if (!link.has_value()) {
        return link.error();
    }
    m_link = link.value();
    m_link_up = false;
    m_channels = channels;
    m_problem.clear();
    return {};
}

core::Result<void> RelayTransport::host(const HostDesc& desc) {
    if (desc.address != "relay") {
        return m_inner->host(desc);
    }
    if (core::Result<void> opened = open_link(desc.channels); !opened.has_value()) {
        return opened;
    }
    m_mode = Mode::Host;
    m_max_guests = std::min<std::uint32_t>(desc.max_peers, 255);
    m_game = desc.game.substr(0, relay::k_longest_game);
    m_room.clear();
    m_room_key.clear();
    m_taking_back = false;
    m_take_back_refused = false;
    return {};
}

core::Result<PeerId> RelayTransport::connect(const ConnectDesc& desc) {
    if (!desc.address.starts_with("relay:")) {
        return m_inner->connect(desc);
    }
    const std::string code = upper(std::string_view(desc.address).substr(6));
    if (!relay::valid_code(code)) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("'{}' isn't a room's code: it has 5 letters and digits",
                                       readable(code))};
    }
    if (core::Result<void> opened = open_link(desc.channels); !opened.has_value()) {
        return opened.error();
    }
    m_mode = Mode::Guest;
    m_code = code;
    m_game = desc.game.substr(0, relay::k_longest_game);
    m_host = m_next++;
    m_host_up = false;
    return m_host;
}

core::Result<void> RelayTransport::search(const SearchDesc& desc) {
    return m_inner->search(desc);
}

core::Result<void> RelayTransport::send(PeerId peer, std::uint8_t channel, Delivery delivery,
                                        std::span<const std::byte> data) {
    if (!relayed(peer)) {
        return m_inner->send(peer, channel, delivery, data);
    }
    if (channel >= m_channels) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("There is no channel {} through the relay", channel)};
    }
    const auto relay_channel = static_cast<std::uint8_t>(channel + 1);
    if (m_mode == Mode::Guest && peer == m_host && m_host_up) {
        return m_inner->send(m_link, relay_channel, delivery, data);
    }
    const auto guest = m_guest_of.find(peer);
    if (m_mode != Mode::Host || guest == m_guest_of.end()) {
        return core::Error{core::ErrorCode::NotFound, std::format("Peer {} isn't connected", peer)};
    }
    std::vector<std::byte> wrapped(4 + data.size());
    for (std::size_t i = 0; i < 4; ++i) {
        wrapped[i] = static_cast<std::byte>(guest->second >> (24 - 8 * i));
    }
    std::memcpy(wrapped.data() + 4, data.data(), data.size());
    return m_inner->send(m_link, relay_channel, delivery, wrapped);
}

void RelayTransport::disconnect(PeerId peer) {
    if (!relayed(peer)) {
        m_inner->disconnect(peer);
        return;
    }
    if (m_mode == Mode::Guest && peer == m_host) {
        m_inner->disconnect(m_link);
        return;
    }
    if (const auto guest = m_guest_of.find(peer); m_mode == Mode::Host && guest != m_guest_of.end()) {
        (void)m_inner->send(m_link, relay::k_control_channel, Delivery::Reliable,
                            Out(Message::Kick).u32(guest->second).bytes());
    }
}

double RelayTransport::now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void RelayTransport::poll(std::vector<Event>& events) {
    if (m_taking_back && m_link == 0 && now() >= m_retry_at) {
        core::Result<PeerId> link = m_inner->connect(ConnectDesc{
            .address = m_settings.address,
            .port = m_settings.port,
            .channels = static_cast<std::uint8_t>(m_channels + 1)});
        if (link.has_value()) {
            m_link = link.value();
            m_link_up = false;
        } else {
            m_retry_at = now() + k_retry_seconds;
        }
    }
    m_raw.clear();
    m_inner->poll(m_raw);
    for (Event& event : m_raw) {
        if (m_mode != Mode::None && event.peer == m_link && event.kind != Event::Kind::Found) {
            on_link(event, events);
        } else {
            events.push_back(std::move(event));
        }
    }
}

void RelayTransport::on_link(const Event& event, std::vector<Event>& events) {
    switch (event.kind) {
    case Event::Kind::Connected: {
        m_link_up = true;
        if (m_mode == Mode::Host) {
            Out host(Message::Host);
            host.u8(relay::k_version)
                .u8(m_channels)
                .u16(static_cast<std::uint16_t>(m_max_guests))
                .text(m_ticket.substr(0, relay::k_longest_ticket))
                .text(m_game);
            if (m_taking_back) {
                host.text(m_room).text(m_room_key);
            }
            (void)m_inner->send(m_link, relay::k_control_channel, Delivery::Reliable, host.bytes());
        } else {
            Out join(Message::Join);
            join.u8(relay::k_version)
                .u8(m_channels)
                .text(m_ticket.substr(0, relay::k_longest_ticket))
                .text(m_code)
                .text(m_game);
            (void)m_inner->send(m_link, relay::k_control_channel, Delivery::Reliable, join.bytes());
        }
        break;
    }
    case Event::Kind::Disconnected:
        lose_link(m_link_up ? "The relay disconnected this player" : "The relay didn't answer",
                  events);
        break;
    case Event::Kind::Received:
        if (event.channel == relay::k_control_channel) {
            on_control(event.data, events);
            break;
        }
        if (event.channel > m_channels) {
            break;
        }
        if (m_mode == Mode::Guest) {
            if (m_host_up) {
                events.push_back(Event{.kind = Event::Kind::Received,
                                       .peer = m_host,
                                       .channel = static_cast<std::uint8_t>(event.channel - 1),
                                       .delivery = event.delivery,
                                       .data = event.data});
            }
            break;
        }
        {
            In in(event.data);
            const std::uint32_t guest = in.u32();
            const auto found = m_guests.find(guest);
            if (in.ok() && found != m_guests.end()) {
                const std::span<const std::byte> payload = in.rest();
                events.push_back(Event{.kind = Event::Kind::Received,
                                       .peer = found->second,
                                       .channel = static_cast<std::uint8_t>(event.channel - 1),
                                       .delivery = event.delivery,
                                       .data = {payload.begin(), payload.end()}});
            }
        }
        break;
    case Event::Kind::Found:
        break;
    }
}

void RelayTransport::on_control(std::span<const std::byte> data, std::vector<Event>& events) {
    In in(data);
    switch (static_cast<Message>(in.u8())) {
    case Message::Room: {
        const std::string code = in.text(relay::k_code_length);
        const std::string key = in.text(relay::k_key_length);
        if (m_mode == Mode::Host && in.done() && relay::valid_code(code)) {
            if (m_taking_back) {
                DREAM_LOG_INFO("Took room {} back on the relay", code);
            } else {
                DREAM_LOG_INFO("Hosting through the relay, in room {}", code);
            }
            m_room = code;
            m_room_key = key;
            m_taking_back = false;
            m_problem.clear();
        }
        break;
    }
    case Message::Joined:
        if (m_mode == Mode::Guest && !m_host_up) {
            m_host_up = true;
            events.push_back(Event{.kind = Event::Kind::Connected,
                                   .peer = m_host,
                                   .address = std::format("relay:{}", m_code)});
        }
        break;
    case Message::Refused: {
        const std::string reason = in.text(relay::k_longest_reason);
        m_problem = in.ok() ? readable(reason) : std::string("The relay refused this player");
        DREAM_LOG_WARNING("The relay refused this player: {}", m_problem);
        m_take_back_refused = m_taking_back;
        break;
    }
    case Message::GuestIn: {
        const std::uint32_t guest = in.u32();
        if (m_mode == Mode::Host && in.done() && !m_guests.contains(guest)) {
            const PeerId peer = m_next++;
            m_guests[guest] = peer;
            m_guest_of[peer] = guest;
            events.push_back(Event{.kind = Event::Kind::Connected,
                                   .peer = peer,
                                   .address = std::format("relay:{}#{}", m_room, guest)});
        }
        break;
    }
    case Message::GuestOut: {
        const std::uint32_t guest = in.u32();
        if (const auto found = m_guests.find(guest); in.done() && found != m_guests.end()) {
            events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = found->second});
            m_guest_of.erase(found->second);
            m_guests.erase(found);
        }
        break;
    }
    default:
        break;
    }
}

void RelayTransport::lose_link(std::string_view why, std::vector<Event>& events) {
    if (m_problem.empty()) {
        m_problem = std::string(why);
    }
    if (m_mode == Mode::Guest) {
        // Never connected, or lost: either way the host is gone.
        events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = m_host});
    }
    for (const auto& [guest, peer] : m_guests) {
        events.push_back(Event{.kind = Event::Kind::Disconnected, .peer = peer});
    }
    m_guests.clear();
    m_guest_of.clear();
    const double time = now();
    if (m_mode == Mode::Host && !m_room_key.empty() && !m_take_back_refused &&
        (!m_taking_back || time < m_take_back_until)) {
        // Keep the room: connect again, and take it back with its key.
        if (!m_taking_back) {
            m_taking_back = true;
            m_take_back_until = time + k_take_back_seconds;
            DREAM_LOG_WARNING("Lost the relay: taking room {} back", m_room);
        }
        m_link = 0;
        m_link_up = false;
        m_retry_at = time + k_retry_seconds;
        return;
    }
    forget_link();
}

void RelayTransport::forget_link() {
    m_room_key.clear();
    m_taking_back = false;
    m_take_back_refused = false;
    m_mode = Mode::None;
    m_link = 0;
    m_link_up = false;
    m_host = 0;
    m_host_up = false;
    m_room.clear();
}

PeerStats RelayTransport::stats(PeerId peer) const {
    if (!relayed(peer)) {
        return m_inner->stats(peer);
    }
    return m_mode == Mode::None ? PeerStats{} : m_inner->stats(m_link);
}

std::uint16_t RelayTransport::port() const {
    return m_inner->port();
}

void RelayTransport::close() {
    m_inner->close();
    m_guests.clear();
    m_guest_of.clear();
    forget_link();
}

} // namespace dream::runtime
