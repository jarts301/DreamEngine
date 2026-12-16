// Online services through a Nakama server (ADR 0119), over its HTTP API, which every platform's
// HTTP requests reach, so the engine needs no WebSocket client. A player signs in with an id kept
// for this device; matchmaking is the game's server module, tools/online/modules/dream.lua,
// called as RPCs and asked again each second until it has found a match. A dedicated server
// offers itself through the same module, with the server's HTTP key.
//
//     [online_services.nakama]
//     url = "https://nakama.example.com"   # Its API; port 7350 by default.
//     server_key = "defaultkey"            # Nakama's socket.server_key, which clients send.
//     http_key = ""                        # Nakama's runtime.http_key: only a dedicated server's.
//     match_timeout_seconds = 120          # A search gives up after this long.
//     poll_seconds = 1                     # How often a search asks again.
//     heartbeat_seconds = 5                # How often a server says it is there.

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
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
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

private:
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
        const std::string message = json.valid() ? json.string("message").value_or(response.body)
                                                 : response.body;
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
    core::Result<std::string> rpc(std::string_view name, const std::string& payload,
                                  bool as_server) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::string path = std::format("/v2/rpc/{}?unwrap=true", name);
            std::string authorization;
            if (as_server) {
                path += "&http_key=" + percent_encode(m_settings.http_key);
            } else {
                if (m_token.empty()) {
                    if (core::Result<void> signed_in = authenticate(); !signed_in.has_value()) {
                        return signed_in.error();
                    }
                }
                authorization = "Bearer " + m_token;
            }
            core::Result<platform::HttpResponse> answer = post(path, payload, authorization);
            if (!answer.has_value()) {
                return answer.error();
            }
            if (answer.value().status == 401 && !as_server && attempt == 0) {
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

    void do_sign_in() {
        if (core::Result<void> signed_in = authenticate(); !signed_in.has_value()) {
            push(Event{.kind = EventKind::Failed,
                       .message = "Signing in failed: " + signed_in.error().message});
            return;
        }
        push(Event{.kind = EventKind::SignedIn, .player = m_player});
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
        const bool fresh_token = m_token.empty();
        core::Result<std::string> answer =
            rpc(search.requested ? "dream_match_status" : "dream_find_match", mode, false);
        if (fresh_token && !m_token.empty()) {
            push(Event{.kind = EventKind::SignedIn, .player = m_player});
        }
        if (!answer.has_value()) {
            finish();
            push(Event{.kind = EventKind::Failed,
                       .message = "Matchmaking failed: " + answer.error().message});
            return;
        }
        const Json json(answer.value());
        if (json.string("status") == std::optional<std::string>{"found"}) {
            // From a server that could be broken, or not Nakama: a match with nowhere to go, or
            // a key that isn't one, fails rather than sending the player there (ADR 0121).
            const std::string address = json.string("address").value_or("");
            const std::int64_t port = json.integer("port").value_or(0);
            const std::string key = json.string("key").value_or("");
            const bool key_ok = key.empty() || (key.size() == 64 && std::ranges::all_of(key, [](char c) {
                                    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
                                }));
            finish();
            if (address.empty() || address.size() > 255 || port < 1 || port > 65535 || !key_ok) {
                push(Event{.kind = EventKind::Failed,
                           .message = "Matchmaking failed: it gave a server that can't be used"});
                return;
            }
            Match match;
            match.address = address;
            match.port = static_cast<std::uint16_t>(port);
            match.server_key = key;
            push(Event{.kind = EventKind::MatchFound, .player = m_player, .match = match});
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
            lock.unlock();
            if (sign_in) {
                do_sign_in();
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
    // Only the worker thread uses these.
    std::string m_token;
    std::string m_player;
    bool m_heartbeat_ok = true;
    bool m_offered_once = false;

    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_stop = false;
    bool m_want_sign_in = false;
    std::optional<Search> m_search;
    std::optional<Server> m_server;
    std::uint32_t m_players = 0;
    Clock::time_point m_heartbeat_due;
    std::vector<Event> m_events;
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
          std::pair{"online_services.nakama.heartbeat_seconds", &settings.heartbeat_seconds}}) {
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
