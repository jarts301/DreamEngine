// Online services through a Nakama server (ADR 0119), over its HTTP API, which every platform's
// HTTP requests reach, so the engine needs no WebSocket client. A player signs in with an id kept
// for this device; matchmaking is the game's server module, tools/online/modules/dream.lua,
// called as RPCs and asked again each second until it has found a match. A dedicated server
// offers itself through the same module, with the server's HTTP key. Names, friends, what players
// are doing, lobbies, checks of players and bans (ADR 0122) are RPCs of the same module, asked
// again while the game wants them: what players are doing every presence_seconds, and the lobby
// this player is in every poll_seconds. So are ranked results, rematches, match history and
// leaderboards (ADR 0131); which modes are ranked is the module's DREAM_RANKED_MODES.
//
//     [online_services.nakama]
//     url = "https://nakama.example.com"   # Its API; port 7350 by default.
//     server_key = "defaultkey"            # Nakama's socket.server_key, which clients send.
//     http_key = ""                        # Nakama's runtime.http_key: only a dedicated server's.
//     match_timeout_seconds = 120          # A search gives up after this long.
//     poll_seconds = 1                     # How often a search asks again.
//     heartbeat_seconds = 5                # How often a server says it is there.
//     presence_seconds = 5                 # How often a player says what they are doing.

#include "dream/core/config.h"
#include "dream/core/json_text.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <yyjson.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace online_services;
using Clock = std::chrono::steady_clock;

struct Settings {
    std::string url;
    std::string server_key = "defaultkey";
    std::string http_key;
    double match_timeout_seconds = 120.0;
    double poll_seconds = 1.0;
    double heartbeat_seconds = 5.0;
    double presence_seconds = 5.0;
};

std::string base64(std::string_view text) {
    constexpr std::string_view digits =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto byte = [&text](std::size_t i) -> std::uint32_t {
        return i < text.size() ? static_cast<std::uint32_t>(static_cast<unsigned char>(text[i]))
                               : 0U;
    };
    std::string out;
    for (std::size_t i = 0; i < text.size(); i += 3) {
        const std::uint32_t n = (byte(i) << 16U) | (byte(i + 1) << 8U) | byte(i + 2);
        const std::size_t left = text.size() - i;
        out += digits[(n >> 18U) & 63U];
        out += digits[(n >> 12U) & 63U];
        out += left > 1 ? digits[(n >> 6U) & 63U] : '=';
        out += left > 2 ? digits[n & 63U] : '=';
    }
    return out;
}

// The base64url text of a JWT's part, decoded.
std::string base64url_decode(std::string_view text) {
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a' + 26;
        }
        if (c >= '0' && c <= '9') {
            return c - '0' + 52;
        }
        if (c == '-' || c == '+') {
            return 62;
        }
        if (c == '_' || c == '/') {
            return 63;
        }
        return -1;
    };
    std::string out;
    unsigned bits = 0;
    int count = 0;
    for (const char c : text) {
        const int v = value(c);
        if (v < 0) {
            continue;
        }
        bits = (bits << 6U) | static_cast<unsigned>(v);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out += static_cast<char>((bits >> static_cast<unsigned>(count)) & 0xFFU);
        }
    }
    return out;
}

std::string percent_encode(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out += c;
        } else {
            out += std::format("%{:02X}", u);
        }
    }
    return out;
}

// A parsed JSON object, freed with it.
class Json {
public:
    explicit Json(std::string_view text)
        : m_doc(yyjson_read(text.data(), text.size(), 0), &yyjson_doc_free) {}

    [[nodiscard]] bool valid() const {
        return m_doc != nullptr && yyjson_is_obj(yyjson_doc_get_root(m_doc.get()));
    }
    [[nodiscard]] std::optional<std::string> string(const char* key) const {
        yyjson_val* value = field(key);
        if (value == nullptr || !yyjson_is_str(value)) {
            return std::nullopt;
        }
        return std::string(yyjson_get_str(value), yyjson_get_len(value));
    }
    [[nodiscard]] yyjson_val* root() const {
        return valid() ? yyjson_doc_get_root(m_doc.get()) : nullptr;
    }
    [[nodiscard]] std::optional<std::int64_t> integer(const char* key) const {
        yyjson_val* value = field(key);
        if (value == nullptr || !yyjson_is_num(value)) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(yyjson_get_num(value));
    }

private:
    [[nodiscard]] yyjson_val* field(const char* key) const {
        return valid() ? yyjson_obj_get(yyjson_doc_get_root(m_doc.get()), key) : nullptr;
    }

    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> m_doc;
};

// What an RPC answered: the module's JSON, whether Nakama wrapped it as {"payload": "..."} or not.
std::string unwrap(const std::string& body) {
    const Json json(body);
    if (json.valid()) {
        if (std::optional<std::string> payload = json.string("payload"); payload.has_value()) {
            return *payload;
        }
    }
    return body;
}

// Fields of a JSON value from the module, read as what they should be, or empty.
yyjson_val* value_at(yyjson_val* object, const char* key) {
    return object != nullptr && yyjson_is_obj(object) ? yyjson_obj_get(object, key) : nullptr;
}

std::string text_at(yyjson_val* object, const char* key) {
    yyjson_val* value = value_at(object, key);
    return value != nullptr && yyjson_is_str(value)
               ? std::string(yyjson_get_str(value), yyjson_get_len(value))
               : std::string();
}

std::int64_t number_at(yyjson_val* object, const char* key) {
    yyjson_val* value = value_at(object, key);
    if (value == nullptr || !yyjson_is_num(value)) {
        return 0;
    }
    const double number = yyjson_get_num(value);
    return number > -9.0e15 && number < 9.0e15 ? static_cast<std::int64_t>(number) : 0;
}

bool flag_at(yyjson_val* object, const char* key) {
    yyjson_val* value = value_at(object, key);
    return value != nullptr && yyjson_is_true(value);
}

// Each object of an array, at most `most`; nothing for anything else.
std::vector<yyjson_val*> objects_at(yyjson_val* object, const char* key, std::size_t most) {
    std::vector<yyjson_val*> found;
    yyjson_val* array = value_at(object, key);
    if (array == nullptr || !yyjson_is_arr(array)) {
        return found;
    }
    std::size_t index = 0;
    std::size_t count = 0;
    yyjson_val* item = nullptr;
    yyjson_arr_foreach(array, index, count, item) {
        if (yyjson_is_obj(item) && found.size() < most) {
            found.push_back(item);
        }
    }
    return found;
}

std::uint32_t count_at(yyjson_val* object, const char* key) {
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(number_at(object, key), 0, 1024));
}

Player player_from(yyjson_val* object, const char* id = "id", const char* name = "name") {
    return Player{.id = text_at(object, id), .name = text_at(object, name)};
}

double real_at(yyjson_val* object, const char* key, double otherwise) {
    yyjson_val* value = value_at(object, key);
    if (value == nullptr || !yyjson_is_num(value)) {
        return otherwise;
    }
    const double number = yyjson_get_num(value);
    return std::isfinite(number) ? number : otherwise;
}

// A rating as the module gives it (ADR 0131): {"value", "deviation", "volatility", "matches"}.
Rating rating_from(yyjson_val* object) {
    const Rating fresh;
    return Rating{.value = real_at(object, "value", fresh.value),
                  .deviation = real_at(object, "deviation", fresh.deviation),
                  .volatility = real_at(object, "volatility", fresh.volatility),
                  .matches = static_cast<std::uint32_t>(
                      std::clamp<std::int64_t>(number_at(object, "matches"), 0, 1'000'000'000))};
}

// {"player", "score", "before", "after"} for each player of a ranked match.
std::vector<PlayerResult> results_from(yyjson_val* object, const char* key) {
    std::vector<PlayerResult> results;
    for (yyjson_val* entry : objects_at(object, key, 16)) {
        results.push_back(PlayerResult{.player = player_from(value_at(entry, "player")),
                                       .score = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                                           number_at(entry, "score"), INT32_MIN, INT32_MAX)),
                                       .before = rating_from(value_at(entry, "before")),
                                       .after = rating_from(value_at(entry, "after"))});
    }
    return results;
}

Activity activity_from(std::string_view text) {
    if (text == "online") {
        return Activity::Online;
    }
    if (text == "lobby") {
        return Activity::InLobby;
    }
    if (text == "playing") {
        return Activity::Playing;
    }
    return Activity::Offline;
}

std::string_view activity_name(Activity activity) {
    switch (activity) {
    case Activity::InLobby:
        return "lobby";
    case Activity::Playing:
        return "playing";
    default:
        return "online";
    }
}

FriendState friend_state_from(std::string_view text) {
    if (text == "asked") {
        return FriendState::Asked;
    }
    if (text == "asked_you") {
        return FriendState::AskedYou;
    }
    if (text == "blocked") {
        return FriendState::Blocked;
    }
    return FriendState::Friend;
}

Lobby lobby_from(yyjson_val* object) {
    Lobby lobby;
    lobby.id = text_at(object, "id");
    lobby.code = text_at(object, "code");
    lobby.mode = text_at(object, "mode");
    lobby.owner = text_at(object, "owner");
    lobby.listed = flag_at(object, "listed");
    lobby.max_players = count_at(object, "max_players");
    lobby.data = text_at(object, "data");
    for (yyjson_val* member : objects_at(object, "members", 64)) {
        lobby.members.push_back(
            LobbyMember{.player = player_from(member), .ready = flag_at(member, "ready")});
    }
    return lobby;
}

// A match from a server that could be broken, or not Nakama: one with nowhere to go, or a key
// that isn't one, isn't a match (ADR 0121).
std::optional<Match> usable_match(yyjson_val* object) {
    const std::string address = text_at(object, "address");
    const std::int64_t port = number_at(object, "port");
    const std::string key = text_at(object, "key");
    const bool key_ok = key.empty() || (key.size() == 64 && std::ranges::all_of(key, [](char c) {
                                            return std::isxdigit(static_cast<unsigned char>(c)) !=
                                                   0;
                                        }));
    // A lobby started on the relay: its room, and the host's key.
    if (const std::string relay = text_at(object, "relay"); !relay.empty()) {
        if (relay.size() != 5 || !key_ok || !std::ranges::all_of(relay, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0;
            })) {
            return std::nullopt;
        }
        return Match{.server_key = key, .relay = relay};
    }
    if (address.empty() || address.size() > 255 || port < 1 || port > 65535 || !key_ok) {
        return std::nullopt;
    }
    return Match{.address = address, .port = static_cast<std::uint16_t>(port), .server_key = key};
}

// A session token as a player gives it to a server: only what a JWT has, so it can go in a header.
bool token_shape(std::string_view token) {
    return !token.empty() && token.size() <= 4096 && std::ranges::all_of(token, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' ||
               c == '.' || c == '=';
    });
}


class NakamaOnline final : public OnlineService {
public:
    explicit NakamaOnline(Settings settings) : m_settings(std::move(settings)) {}

    ~NakamaOnline() override {
        {
            const std::scoped_lock lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    bool available() const override {
        return true;
    }

    core::Result<void> start(const Context& context) override {
        m_send = context.send;
        m_version = context.version;
        if (!m_send) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Nakama needs a way to send HTTP requests"};
        }
        core::Result<std::string> kept =
            context.files.read ? context.files.read(context.device_file)
                               : core::Result<std::string>{
                                     core::Error{core::ErrorCode::NotFound, "no files"}};
        if (kept.has_value() && kept.value().size() >= 10) {
            m_device = kept.value();
            while (!m_device.empty() && (m_device.back() == '\n' || m_device.back() == '\r')) {
                m_device.pop_back();
            }
        } else {
            m_device = core::random_id();
            if (context.files.write) {
                if (core::Result<void> written = context.files.write(context.device_file, m_device);
                    !written.has_value()) {
                    return written.error();
                }
            }
        }
        m_thread = std::thread([this] { run(); });
        return {};
    }

    void sign_in() override {
        {
            const std::scoped_lock lock(m_mutex);
            m_want_sign_in = true;
        }
        m_wake.notify_all();
    }

    void find_match(std::string_view mode) override {
        {
            const std::scoped_lock lock(m_mutex);
            m_search = Search{.mode = std::string(mode), .since = Clock::now()};
        }
        m_wake.notify_all();
    }

    void cancel_match() override {
        {
            const std::scoped_lock lock(m_mutex);
            if (m_search.has_value()) {
                m_search->cancelled = true;
            }
        }
        m_wake.notify_all();
    }

    void offer_server(const Server& server) override {
        {
            const std::scoped_lock lock(m_mutex);
            m_server = server;
            m_heartbeat_due = Clock::now();
        }
        m_wake.notify_all();
    }

    void set_server_players(std::uint32_t players) override {
        {
            const std::scoped_lock lock(m_mutex);
            if (players != m_players) {
                m_players = players;
                m_heartbeat_due = Clock::now();
            }
        }
        m_wake.notify_all();
    }

    void poll(std::vector<Event>& events) override {
        const std::scoped_lock lock(m_mutex);
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

    bool social() const override {
        return true;
    }

    void set_name(std::string_view name) override {
        queue([this, payload = std::format("{{\"name\":{}}}", core::json_string(name))] {
            const core::Result<std::string> answer = rpc("dream_set_name", payload, false);
            if (!answer.has_value()) {
                fail("Changing the name", answer.error());
                return;
            }
            m_name = text_at(Json(answer.value()).root(), "name");
            push(Event{.kind = EventKind::NameSet, .player = m_player, .player_name = m_name});
        });
    }

    void set_activity(Activity activity) override {
        {
            const std::scoped_lock lock(m_mutex);
            if (activity == Activity::Offline) {
                m_activity.reset();
            } else {
                m_activity = activity;
                m_presence_due = Clock::now();
            }
        }
        m_wake.notify_all();
    }

    void add_friend(std::string_view name) override {
        queue([this, payload = std::format("{{\"name\":{}}}", core::json_string(name))] {
            friend_call("dream_add_friend", payload, "Adding a friend");
        });
    }

    void remove_friend(std::string_view player_id) override {
        queue([this, payload = std::format("{{\"id\":{}}}", core::json_string(player_id))] {
            friend_call("dream_remove_friend", payload, "Removing a friend");
        });
    }

    void block(std::string_view player_id) override {
        queue([this, payload = std::format("{{\"id\":{}}}", core::json_string(player_id))] {
            friend_call("dream_block", payload, "Blocking a player");
        });
    }

    void create_lobby(const LobbyDesc& desc) override {
        queue([this, payload = std::format(
                         "{{\"mode\":{},\"max_players\":{},\"listed\":{},\"data\":{}}}",
                         core::json_string(desc.mode), desc.max_players,
                         desc.listed ? "true" : "false", core::json_string(desc.data))] {
            entered(rpc("dream_lobby_create", payload, false), "Making a lobby");
        });
    }

    void join_lobby(std::string_view id_or_code) override {
        queue([this, payload = std::format("{{\"lobby\":{}}}", core::json_string(id_or_code))] {
            entered(rpc("dream_lobby_join", payload, false), "Joining the lobby");
        });
    }

    void leave_lobby() override {
        queue([this] {
            if (!m_lobby.has_value()) {
                return;
            }
            (void)rpc("dream_lobby_leave", "{}", false);
            set_lobby(std::nullopt, 0);
            push(Event{.kind = EventKind::LobbyLeft, .message = "You left the lobby"});
        });
    }

    void find_lobbies(std::string_view mode) override {
        queue([this, payload = std::format("{{\"mode\":{}}}", core::json_string(mode))] {
            const core::Result<std::string> answer = rpc("dream_lobby_find", payload, false);
            if (!answer.has_value()) {
                fail("Finding lobbies", answer.error());
                return;
            }
            const Json json(answer.value());
            Event event{.kind = EventKind::LobbiesFound};
            for (yyjson_val* lobby : objects_at(json.root(), "lobbies", 100)) {
                event.lobbies.push_back(LobbySummary{.id = text_at(lobby, "id"),
                                                     .mode = text_at(lobby, "mode"),
                                                     .owner_name = text_at(lobby, "owner_name"),
                                                     .players = count_at(lobby, "players"),
                                                     .max_players = count_at(lobby, "max_players")});
            }
            push(std::move(event));
        });
    }

    void invite(std::string_view player_id) override {
        queue([this, payload = std::format("{{\"id\":{}}}", core::json_string(player_id))] {
            lobby_call("dream_lobby_invite", payload, "Inviting a friend");
        });
    }

    void set_ready(bool ready) override {
        queue([this, payload = std::format("{{\"ready\":{}}}", ready ? "true" : "false")] {
            lobby_call("dream_lobby_ready", payload, "Saying the player is ready");
        });
    }

    void set_lobby_data(std::string_view data) override {
        queue([this, payload = std::format("{{\"data\":{}}}", core::json_string(data))] {
            lobby_call("dream_lobby_data", payload, "Changing the lobby");
        });
    }

    void send_lobby_message(std::string_view text) override {
        queue([this, payload = std::format("{{\"text\":{}}}", core::json_string(text))] {
            lobby_call("dream_lobby_message", payload, "Sending the message");
        });
    }

    void start_lobby() override {
        queue([this] { lobby_call("dream_lobby_start", "{}", "Starting the match"); });
    }

    void start_lobby_on_relay(std::string_view room, std::string_view host_key) override {
        queue([this, payload = std::format("{{\"relay\":{},\"key\":{}}}", core::json_string(room),
                                           core::json_string(host_key))] {
            lobby_call("dream_lobby_start", payload, "Starting the match");
        });
    }

    void request_relay_ticket(std::string_view region, std::string_view room) override {
        queue([this, payload = std::format("{{\"region\":{},\"room\":{}}}",
                                           core::json_string(region), core::json_string(room))] {
            const core::Result<std::string> answer = rpc("dream_relay_ticket", payload, false);
            if (!answer.has_value()) {
                fail("Getting a relay ticket", answer.error());
                return;
            }
            const Json json(answer.value());
            const std::string ticket = text_at(json.root(), "ticket");
            if (ticket.empty() || ticket.size() > 512) {
                fail("Getting a relay ticket",
                     core::Error{core::ErrorCode::ParseError, "the answer has no ticket"});
                return;
            }
            Event event{.kind = EventKind::RelayTicket, .player = m_player, .token = ticket};
            // The relay to use, when the services hand them out (ADR 0130).
            const std::string address = text_at(json.root(), "address");
            const std::int64_t port = number_at(json.root(), "port");
            if (!address.empty()) {
                if (address.size() > 255 || port < 1 || port > 65535) {
                    fail("Getting a relay ticket",
                         core::Error{core::ErrorCode::ParseError, "the answer's relay is broken"});
                    return;
                }
                event.match = Match{.address = address, .port = static_cast<std::uint16_t>(port)};
                event.text = text_at(json.root(), "region");
            }
            push(std::move(event));
        });
    }

    void verify_player(std::uint32_t ticket, std::string_view token) override {
        queue([this, ticket, token = std::string(token)] {
            if (!token_shape(token)) {
                fail("Checking the player",
                     core::Error{core::ErrorCode::InvalidArgument, "that isn't a session"},
                     ticket);
                return;
            }
            const core::Result<std::string> answer = rpc("dream_hello", "{}", false, token);
            if (!answer.has_value()) {
                fail("Checking the player", answer.error(), ticket);
                return;
            }
            const Json json(answer.value());
            const Player player = player_from(json.root());
            if (yyjson_val* banned = value_at(json.root(), "banned"); banned != nullptr) {
                push(Event{.kind = EventKind::Banned,
                           .message = banned_text(banned),
                           .from = player,
                           .ticket = ticket});
                return;
            }
            if (player.id.empty()) {
                fail("Checking the player",
                     core::Error{core::ErrorCode::ParseError, "Nakama gave no player"}, ticket);
                return;
            }
            push(Event{.kind = EventKind::PlayerVerified, .from = player, .ticket = ticket});
        });
    }

    void ban(std::string_view player_id, std::string_view reason, double minutes) override {
        queue([this, player = std::string(player_id), minutes,
               payload = std::format("{{\"player\":{},\"reason\":{},\"minutes\":{}}}",
                                     core::json_string(player_id), core::json_string(reason),
                                     minutes)] {
            if (m_settings.http_key.empty()) {
                fail("Banning a player", core::Error{core::ErrorCode::InvalidArgument,
                                                     "it needs online_services.nakama.http_key"});
                return;
            }
            if (!std::isfinite(minutes) || minutes <= 0.0 || player.empty()) {
                fail("Banning a player", core::Error{core::ErrorCode::InvalidArgument,
                                                     "it needs a player and minutes above 0"});
                return;
            }
            const core::Result<std::string> answer = rpc("dream_ban", payload, true);
            if (!answer.has_value()) {
                fail("Banning a player", answer.error());
                return;
            }
            push(Event{.kind = EventKind::Banned, .from = Player{.id = player}});
        });
    }

    bool ranked() const override {
        return true;
    }

    void report_result(std::span<const Score> scores) override {
        std::string payload = "{\"server\":" + core::json_string(offered_id()) + ",\"scores\":[";
        for (std::size_t i = 0; i < scores.size(); ++i) {
            payload += std::format("{}{{\"player\":{},\"score\":{}}}", i == 0 ? "" : ",",
                                   core::json_string(scores[i].player), scores[i].score);
        }
        payload += "]}";
        server_call("dream_report_result", std::move(payload), "Reporting the result",
                    [this](const Json& json) {
                        push(Event{.kind = EventKind::ResultRecorded,
                                   .text = text_at(json.root(), "mode"),
                                   .results = results_from(json.root(), "results")});
                    });
    }

    void request_rematch(std::span<const std::string> players) override {
        std::string payload = "{\"server\":" + core::json_string(offered_id()) + ",\"players\":[";
        for (std::size_t i = 0; i < players.size(); ++i) {
            payload += (i == 0 ? "" : ",") + core::json_string(players[i]);
        }
        payload += "]}";
        server_call(
            "dream_rematch", std::move(payload), "Making a rematch", [this](const Json& json) {
                push(Event{.kind = EventKind::RematchReady, .text = text_at(json.root(), "mode")});
            });
    }

    void request_match_history(std::uint32_t count) override {
        queue([this, payload = std::format("{{\"count\":{}}}", count)] {
            const core::Result<std::string> answer = rpc("dream_match_history", payload, false);
            if (!answer.has_value()) {
                fail("Reading the match history", answer.error());
                return;
            }
            const Json json(answer.value());
            Event event{.kind = EventKind::MatchHistory};
            for (yyjson_val* entry : objects_at(json.root(), "matches", 20)) {
                event.history.push_back(PastMatch{.mode = text_at(entry, "mode"),
                                                  .ended_ms = number_at(entry, "ended"),
                                                  .players = results_from(entry, "players")});
            }
            push(std::move(event));
        });
    }

    void request_leaderboard(std::string_view mode, LeaderboardRange range,
                             std::uint32_t count) override {
        queue([this, payload = std::format(
                         "{{\"mode\":{},\"range\":\"{}\",\"count\":{}}}", core::json_string(mode),
                         range == LeaderboardRange::AroundMe ? "around" : "top", count)] {
            const core::Result<std::string> answer = rpc("dream_leaderboard", payload, false);
            if (!answer.has_value()) {
                fail("Reading the leaderboard", answer.error());
                return;
            }
            const Json json(answer.value());
            Event event{.kind = EventKind::LeaderboardFound, .text = text_at(json.root(), "mode")};
            for (yyjson_val* entry : objects_at(json.root(), "entries", 50)) {
                event.leaderboard.push_back(
                    LeaderboardEntry{.rank = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                                         number_at(entry, "rank"), 0, UINT32_MAX)),
                                     .player = player_from(value_at(entry, "player")),
                                     .rating = rating_from(value_at(entry, "rating"))});
            }
            push(std::move(event));
        });
    }

private:
    // The id of the server this program offered; empty when it offered none.
    std::string offered_id() {
        const std::scoped_lock lock(m_mutex);
        return m_server.has_value() ? m_server->id : std::string();
    }

    // A dedicated server's call with the HTTP key, answered by `done` with the module's JSON.
    void server_call(std::string_view rpc_name, std::string payload, std::string_view what,
                     std::function<void(const Json&)> done) {
        queue([this, rpc_name = std::string(rpc_name), payload = std::move(payload),
               what = std::string(what), done = std::move(done)] {
            if (m_settings.http_key.empty()) {
                fail(what, core::Error{core::ErrorCode::InvalidArgument,
                                       "it needs online_services.nakama.http_key"});
                return;
            }
            const core::Result<std::string> answer = rpc(rpc_name, payload, true);
            if (!answer.has_value()) {
                fail(what, answer.error());
                return;
            }
            done(Json(answer.value()));
        });
    }

    struct Search {
        std::string mode;
        Clock::time_point since;
        bool requested = false;
        bool cancelled = false;
        Clock::time_point next_poll;
    };

    void push(Event event) {
        const std::scoped_lock lock(m_mutex);
        m_events.push_back(std::move(event));
    }

    [[nodiscard]] core::Result<platform::HttpResponse>
    post(const std::string& path, std::string body, std::string authorization) {
        platform::HttpRequest request;
        request.url = m_settings.url + path;
        request.headers = {{"Content-Type", "application/json"},
                           {"Accept", "application/json"}};
        if (!authorization.empty()) {
            request.headers.emplace_back("Authorization", std::move(authorization));
        }
        request.body.resize(body.size());
        std::memcpy(request.body.data(), body.data(), body.size());
        request.timeout_seconds = 15;
        return m_send(request);
    }

    static core::Error refused(const platform::HttpResponse& response) {
        const Json json(response.body);
        std::string message = json.valid() ? json.string("message").value_or(response.body)
                                           : response.body;
        // A Lua error() starts with where it was raised, "…/dream.lua:302: ", which isn't for
        // players: the words after it are.
        if (const std::size_t lua = message.find(".lua:"); lua != std::string::npos) {
            if (const std::size_t words = message.find(": ", lua + 5); words != std::string::npos &&
                message.find_first_not_of("0123456789", lua + 5) == words) {
                message.erase(0, words + 2);
            }
        }
        return core::Error{core::ErrorCode::IoError,
                           std::format("Nakama answered {}: {}", response.status, message)};
    }

    // Signs in with this device's id, making the account the first time.
    core::Result<void> authenticate() {
        core::Result<platform::HttpResponse> answer =
            post("/v2/account/authenticate/device?create=true",
                 std::format("{{\"id\":{}}}", core::json_string(m_device)),
                 "Basic " + base64(m_settings.server_key + ":"));
        if (!answer.has_value()) {
            return answer.error();
        }
        if (answer.value().status != 200) {
            return refused(answer.value());
        }
        const Json json(answer.value().body);
        const std::optional<std::string> token = json.string("token");
        if (!token.has_value()) {
            return core::Error{core::ErrorCode::ParseError, "Nakama gave no session"};
        }
        m_token = *token;
        // The player's id is the session token's "uid".
        const std::size_t first = m_token.find('.');
        const std::size_t second = m_token.find('.', first + 1);
        if (first != std::string::npos && second != std::string::npos) {
            const Json claims(base64url_decode(
                std::string_view(m_token).substr(first + 1, second - first - 1)));
            m_player = claims.string("uid").value_or("");
        }
        return {};
    }

    // Calls the game's server module, as the player, or as the server with its HTTP key. Signs in
    // again once if the session has ended.
    // With `bearer`, as the player whose session it is, as a server checks a player.
    core::Result<std::string> rpc(std::string_view name, const std::string& payload,
                                  bool as_server, std::string_view bearer = {}) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::string path = std::format("/v2/rpc/{}?unwrap=true", name);
            std::string authorization;
            if (as_server) {
                path += "&http_key=" + percent_encode(m_settings.http_key);
            } else if (!bearer.empty()) {
                authorization = "Bearer " + std::string(bearer);
            } else {
                if (m_token.empty()) {
                    if (core::Result<void> signed_in = sign_in_now(); !signed_in.has_value()) {
                        return signed_in.error();
                    }
                }
                authorization = "Bearer " + m_token;
            }
            core::Result<platform::HttpResponse> answer = post(path, payload, authorization);
            if (!answer.has_value()) {
                return answer.error();
            }
            if (answer.value().status == 401 && !as_server && bearer.empty() && attempt == 0) {
                m_token.clear();
                continue;
            }
            if (answer.value().status != 200) {
                return refused(answer.value());
            }
            return unwrap(answer.value().body);
        }
        return core::Error{core::ErrorCode::IoError, "Nakama refused the session"};
    }

    // Signs in, learns the player's name, and refuses a banned player. SignedIn the first time.
    core::Result<void> sign_in_now() {
        if (core::Result<void> signed_in = authenticate(); !signed_in.has_value()) {
            return signed_in;
        }
        core::Result<std::string> answer = rpc(
            "dream_hello", std::format("{{\"version\":{}}}", core::json_string(m_version)), false);
        if (!answer.has_value()) {
            m_token.clear();
            return answer.error();
        }
        const Json json(answer.value());
        if (yyjson_val* banned = value_at(json.root(), "banned"); banned != nullptr) {
            m_token.clear();
            return core::Error{core::ErrorCode::InvalidArgument, banned_text(banned)};
        }
        if (const std::string oldest = text_at(json.root(), "update_required"); !oldest.empty()) {
            m_token.clear();
            if (!m_update_told) {
                m_update_told = true;
                push(Event{.kind = EventKind::UpdateRequired, .text = oldest});
            }
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("version {} or newer is needed: update the game", oldest)};
        }
        m_name = text_at(json.root(), "name");
        if (!m_announced) {
            m_announced = true;
            push(Event{.kind = EventKind::SignedIn,
                       .player = m_player,
                       .player_name = m_name,
                       .token = m_token});
        }
        return {};
    }

    static std::string banned_text(yyjson_val* banned) {
        const std::int64_t until = number_at(banned, "until");
        const std::int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::system_clock::now().time_since_epoch())
                                        .count();
        const std::int64_t minutes = std::max<std::int64_t>(1, (until - now_ms + 59'999) / 60'000);
        return std::format("Banned for {} more minutes: {}", minutes, text_at(banned, "reason"));
    }

    void do_sign_in() {
        if (!m_token.empty()) {
            push(Event{.kind = EventKind::SignedIn,
                       .player = m_player,
                       .player_name = m_name,
                       .token = m_token});
            return;
        }
        m_announced = false;
        if (core::Result<void> signed_in = sign_in_now(); !signed_in.has_value()) {
            push(Event{.kind = EventKind::Failed,
                       .message = "Signing in failed: " + signed_in.error().message});
        }
    }

    void found(yyjson_val* object) {
        const std::optional<Match> match = usable_match(object);
        if (!match.has_value()) {
            push(Event{.kind = EventKind::Failed,
                       .message = "Matchmaking failed: it gave a server that can't be used"});
            return;
        }
        push(Event{.kind = EventKind::MatchFound, .player = m_player, .match = *match});
    }

    // Social calls, run on the worker thread ----------------------------------------------------

    void fail(std::string_view what, const core::Error& error, std::uint32_t ticket = 0) {
        push(Event{.kind = EventKind::Failed,
                   .message = std::format("{} failed: {}", what, error.message),
                   .ticket = ticket});
    }

    // Says what this player is doing, and reads their friends and invites: FriendsChanged when
    // the friends changed, or always with `changed`.
    void do_presence(Activity activity, bool changed) {
        const core::Result<std::string> answer = rpc(
            "dream_presence",
            std::format("{{\"activity\":{}}}", core::json_string(activity_name(activity))), false);
        if (!answer.has_value()) {
            if (m_presence_ok) {
                fail("Saying what this player is doing", answer.error());
            }
            m_presence_ok = false;
            return;
        }
        m_presence_ok = true;
        const Json json(answer.value());
        std::vector<Friend> friends;
        for (yyjson_val* entry : objects_at(json.root(), "friends", 1000)) {
            friends.push_back(Friend{.player = player_from(entry),
                                     .state = friend_state_from(text_at(entry, "state")),
                                     .activity = activity_from(text_at(entry, "activity")),
                                     .lobby = text_at(entry, "lobby")});
        }
        for (const Friend& entry : friends) {
            if (entry.state != FriendState::AskedYou) {
                continue;
            }
            const bool known = std::ranges::any_of(m_friends, [&entry](const Friend& before) {
                return before.player.id == entry.player.id &&
                       before.state == FriendState::AskedYou;
            });
            if (!known) {
                push(Event{.kind = EventKind::FriendAsked, .from = entry.player});
            }
        }
        if (changed || friends != m_friends || !m_friends_told) {
            m_friends = friends;
            m_friends_told = true;
            push(Event{.kind = EventKind::FriendsChanged, .friends = friends});
        }
        for (yyjson_val* invite : objects_at(json.root(), "invites", 10)) {
            Event event{.kind = EventKind::Invited, .from = player_from(invite, "from", "name")};
            event.lobby.id = text_at(invite, "lobby");
            event.lobby.code = text_at(invite, "code");
            push(std::move(event));
        }
    }

    Activity current_activity() {
        const std::scoped_lock lock(m_mutex);
        return m_activity.value_or(Activity::Online);
    }

    void friend_call(std::string_view rpc_name, const std::string& payload, std::string_view what) {
        const core::Result<std::string> answer = rpc(rpc_name, payload, false);
        if (!answer.has_value()) {
            fail(what, answer.error());
            return;
        }
        do_presence(current_activity(), true);
    }

    void set_lobby(std::optional<Lobby> lobby, std::int64_t version) {
        if (!lobby.has_value() || !m_lobby.has_value() || m_lobby->id != lobby->id) {
            m_lobby_seq = 0;
            m_lobby_match_told = false;
        }
        m_lobby = std::move(lobby);
        m_lobby_version = version;
        const std::scoped_lock lock(m_mutex);
        m_in_lobby = m_lobby.has_value();
        m_lobby_due = Clock::now();
    }

    // A lobby joined or made: LobbyChanged.
    void entered(const core::Result<std::string>& answer, std::string_view what) {
        if (!answer.has_value()) {
            fail(what, answer.error());
            return;
        }
        const Json json(answer.value());
        yyjson_val* lobby = value_at(json.root(), "lobby");
        if (lobby == nullptr || text_at(lobby, "id").empty()) {
            fail(what, core::Error{core::ErrorCode::ParseError, "Nakama gave no lobby"});
            return;
        }
        set_lobby(lobby_from(lobby), number_at(lobby, "version"));
        push(Event{.kind = EventKind::LobbyChanged, .lobby = *m_lobby});
    }

    void lobby_status() {
        if (!m_lobby.has_value()) {
            return;
        }
        const core::Result<std::string> answer =
            rpc("dream_lobby_status", std::format("{{\"after\":{}}}", m_lobby_seq), false);
        if (!answer.has_value()) {
            return; // Asked again at the next poll: a lobby keeps a member for 15 seconds.
        }
        const Json json(answer.value());
        if (flag_at(json.root(), "gone")) {
            set_lobby(std::nullopt, 0);
            push(Event{.kind = EventKind::LobbyLeft, .message = "The lobby closed"});
            return;
        }
        yyjson_val* lobby = value_at(json.root(), "lobby");
        if (lobby == nullptr) {
            return;
        }
        if (const std::int64_t version = number_at(lobby, "version"); version != m_lobby_version) {
            m_lobby = lobby_from(lobby);
            m_lobby_version = version;
            push(Event{.kind = EventKind::LobbyChanged, .lobby = *m_lobby});
        }
        for (yyjson_val* message : objects_at(json.root(), "messages", 100)) {
            const std::int64_t seq = number_at(message, "seq");
            if (seq <= m_lobby_seq) {
                continue;
            }
            m_lobby_seq = seq;
            push(Event{.kind = EventKind::LobbyMessage,
                       .from = player_from(message, "from", "name"),
                       .text = text_at(message, "text")});
        }
        // A lobby's match is given for a minute; after it, the lobby may start another.
        if (yyjson_val* match = value_at(json.root(), "match"); match == nullptr) {
            m_lobby_match_told = false;
        } else if (!m_lobby_match_told) {
            m_lobby_match_told = true;
            found(match);
        }
    }

    void lobby_call(std::string_view rpc_name, const std::string& payload, std::string_view what) {
        const core::Result<std::string> answer = rpc(rpc_name, payload, false);
        if (!answer.has_value()) {
            fail(what, answer.error());
            return;
        }
        lobby_status();
    }

    void queue(std::function<void()> job) {
        {
            const std::scoped_lock lock(m_mutex);
            m_jobs.push_back(std::move(job));
        }
        m_wake.notify_all();
    }


    // One step of a search: asks to join, or asks again whether a match is found.
    void step_search(Search search) {
        const auto finish = [this] {
            const std::scoped_lock lock(m_mutex);
            m_search.reset();
        };
        const std::string mode = std::format("{{\"mode\":{}}}", core::json_string(search.mode));
        if (search.cancelled) {
            (void)rpc("dream_cancel_match", mode, false);
            finish();
            push(Event{.kind = EventKind::Cancelled});
            return;
        }
        core::Result<std::string> answer =
            rpc(search.requested ? "dream_match_status" : "dream_find_match", mode, false);
        if (!answer.has_value()) {
            finish();
            push(Event{.kind = EventKind::Failed,
                       .message = "Matchmaking failed: " + answer.error().message});
            return;
        }
        const Json json(answer.value());
        if (json.string("status") == std::optional<std::string>{"found"}) {
            finish();
            found(json.root());
            return;
        }
        const double waited =
            std::chrono::duration<double>(Clock::now() - search.since).count();
        if (waited > m_settings.match_timeout_seconds) {
            (void)rpc("dream_cancel_match", mode, false);
            finish();
            push(Event{.kind = EventKind::Failed,
                       .message = std::format("No match was found in {:.0f} seconds", waited)});
            return;
        }
        const std::scoped_lock lock(m_mutex);
        if (m_search.has_value() && !m_search->cancelled) {
            m_search->requested = true;
            m_search->next_poll =
                Clock::now() + std::chrono::milliseconds(
                                   static_cast<std::int64_t>(m_settings.poll_seconds * 1000.0));
        }
    }

    void heartbeat(const Server& server, std::uint32_t players) {
        if (m_settings.http_key.empty()) {
            push(Event{.kind = EventKind::Failed,
                       .message = "Offering a server needs online_services.nakama.http_key"});
            const std::scoped_lock lock(m_mutex);
            m_server.reset();
            return;
        }
        const std::string payload = std::format(
            "{{\"id\":{},\"address\":{},\"port\":{},\"key\":{},\"mode\":{},\"players\":{}}}",
            core::json_string(server.id), core::json_string(server.address), server.port,
            core::json_string(server.server_key), core::json_string(server.mode), players);
        const core::Result<std::string> answer = rpc("dream_server_heartbeat", payload, true);
        if (!answer.has_value()) {
            if (m_heartbeat_ok) {
                DREAM_LOG_WARNING("Matchmaking didn't hear from this server: {}",
                                  answer.error().message);
                push(Event{.kind = EventKind::Failed,
                           .message = "Offering the server failed: " + answer.error().message});
            }
            m_heartbeat_ok = false;
            return;
        }
        if (!m_heartbeat_ok || !m_offered_once) {
            DREAM_LOG_INFO("Matchmaking knows this server, as '{}' at {}:{}", server.id,
                           server.address, server.port);
        }
        m_heartbeat_ok = true;
        m_offered_once = true;
    }

    void run() {
        std::unique_lock lock(m_mutex);
        while (!m_stop) {
            m_wake.wait_for(lock, std::chrono::milliseconds(200));
            if (m_stop) {
                break;
            }
            const Clock::time_point now = Clock::now();
            const bool sign_in = std::exchange(m_want_sign_in, false);
            std::optional<Search> search;
            if (m_search.has_value() &&
                (m_search->cancelled || !m_search->requested || now >= m_search->next_poll)) {
                search = m_search;
            }
            std::optional<Server> server;
            const std::uint32_t players = m_players;
            if (m_server.has_value() && now >= m_heartbeat_due) {
                server = m_server;
                m_heartbeat_due =
                    now + std::chrono::milliseconds(
                              static_cast<std::int64_t>(m_settings.heartbeat_seconds * 1000.0));
            }
            std::deque<std::function<void()>> jobs = std::move(m_jobs);
            m_jobs.clear();
            std::optional<Activity> activity;
            if (m_activity.has_value() && now >= m_presence_due) {
                activity = m_activity;
                m_presence_due =
                    now + std::chrono::milliseconds(
                              static_cast<std::int64_t>(m_settings.presence_seconds * 1000.0));
            }
            const bool lobby_due = m_in_lobby && now >= m_lobby_due;
            if (lobby_due) {
                m_lobby_due = now + std::chrono::milliseconds(
                                        static_cast<std::int64_t>(m_settings.poll_seconds * 1000.0));
            }
            lock.unlock();
            if (sign_in) {
                do_sign_in();
            }
            for (std::function<void()>& job : jobs) {
                job();
            }
            if (activity.has_value()) {
                do_presence(*activity, false);
            }
            if (lobby_due) {
                lobby_status();
            }
            if (search.has_value()) {
                step_search(*search);
            }
            if (server.has_value()) {
                heartbeat(*server, players);
            }
            lock.lock();
        }
    }

    Settings m_settings;
    Sender m_send;
    std::string m_device;
    std::string m_version;
    bool m_update_told = false;
    // Only the worker thread uses these.
    std::string m_token;
    std::string m_player;
    bool m_heartbeat_ok = true;
    bool m_offered_once = false;
    std::string m_name;
    bool m_announced = false;
    bool m_presence_ok = true;
    std::vector<Friend> m_friends;
    bool m_friends_told = false;
    std::optional<Lobby> m_lobby;
    std::int64_t m_lobby_version = 0;
    std::int64_t m_lobby_seq = 0;
    bool m_lobby_match_told = false;

    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_stop = false;
    bool m_want_sign_in = false;
    std::optional<Search> m_search;
    std::optional<Server> m_server;
    std::uint32_t m_players = 0;
    Clock::time_point m_heartbeat_due;
    std::vector<Event> m_events;
    std::deque<std::function<void()>> m_jobs;
    std::optional<Activity> m_activity;
    Clock::time_point m_presence_due;
    bool m_in_lobby = false;
    Clock::time_point m_lobby_due;
    std::thread m_thread;
};

core::Result<std::unique_ptr<OnlineService>> create(const core::Config& config) {
    Settings settings;
    const std::optional<std::string_view> url = config.get_string("online_services.nakama.url");
    if (!url.has_value() || url->empty()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'online_services.nakama.url' must give Nakama's address, "
                           "such as \"http://127.0.0.1:7350\""};
    }
    settings.url = std::string(*url);
    while (!settings.url.empty() && settings.url.back() == '/') {
        settings.url.pop_back();
    }
    settings.server_key = std::string(
        config.get_string("online_services.nakama.server_key").value_or("defaultkey"));
    settings.http_key =
        std::string(config.get_string("online_services.nakama.http_key").value_or(""));
    for (const auto& [key, field] :
         {std::pair{"online_services.nakama.match_timeout_seconds",
                    &settings.match_timeout_seconds},
          std::pair{"online_services.nakama.poll_seconds", &settings.poll_seconds},
          std::pair{"online_services.nakama.heartbeat_seconds", &settings.heartbeat_seconds},
          std::pair{"online_services.nakama.presence_seconds", &settings.presence_seconds}}) {
        if (!config.contains(key)) {
            continue;
        }
        std::optional<double> value = config.get_float(key);
        if (!value.has_value()) {
            if (const std::optional<std::int64_t> whole = config.get_int(key); whole.has_value()) {
                value = static_cast<double>(*whole);
            }
        }
        if (!value.has_value() || *value <= 0.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be a number of seconds over 0", key)};
        }
        *field = *value;
    }
    return std::unique_ptr<OnlineService>{std::make_unique<NakamaOnline>(std::move(settings))};
}

} // namespace

[[nodiscard]] core::Result<void> register_online_services_nakama(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<OnlineService>{.name = "nakama", .create = &create});
}

} // namespace dream::modules
