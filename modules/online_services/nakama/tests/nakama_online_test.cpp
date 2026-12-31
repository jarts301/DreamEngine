#include "dream/core/config.h"
#include "dream/core/json_text.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <ostream> // Needed for doctest to print std::string.
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_online_services_nakama(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::online_services;

namespace {

std::unique_ptr<OnlineService> make(std::string_view extra = "") {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_online_services_nakama(registry).has_value();
    REQUIRE(registered);
    const std::string text = std::string("[online_services.nakama]\nurl = \"http://nakama:7350/\"\n"
                                         "poll_seconds = 0.05\n") +
                             std::string(extra);
    const core::Config config = core::Config::parse(text).value();
    auto created = registry.create<OnlineService>(std::vector<std::string>{"nakama"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

// A session token whose claims are {"uid":"player-7"}: header.claims.signature.
const std::string k_token = "eyJhbGciOiJIUzI1NiJ9.eyJ1aWQiOiJwbGF5ZXItNyJ9.sig";
// Other players' sessions, which a server checks: one banned, one Nakama doesn't know.
const std::string k_banned_token = "banned.player.sig";
const std::string k_unknown_token = "unknown.player.sig";
// Another player's, whose claims are {"uid":"player-8"}.
const std::string k_other_token = "eyJhbGciOiJIUzI1NiJ9.eyJ1aWQiOiJwbGF5ZXItOCJ9.sig";

// A lobby as the module gives it.
const std::string k_lobby =
    R"({"id":"lobby-1","code":"ABCDE","mode":"duo","owner":"player-7","listed":false,)"
    R"("max_players":2,"version":VERSION,"members":[{"id":"player-7","name":"Ana","ready":true})"
    R"(MORE]})";

// Answers as Nakama and the game's module would, and keeps what was asked.
struct FakeNakama {
    std::mutex mutex;
    std::vector<platform::HttpRequest> requests;
    int status_calls_before_found = 2;
    int refuse_sessions = 0;
    int lobby_status_calls = 0;
    bool down = false;
    // The lobby starts on the relay rather than a server.
    bool relay_lobby = false;
    // Whether the module hands out relays (ADR 0130).
    bool relays = false;
    // Whether loading data answers something else (ADR 0150).
    bool broken_data = false;
    // Whether another player has the account being linked (ADR 0152).
    bool account_in_use = false;
    bool refuse_links = false;

    static std::string body_of(const platform::HttpRequest& request) {
        return {reinterpret_cast<const char*>(request.body.data()), request.body.size()};
    }

    static std::string lobby(int version, std::string_view more) {
        std::string text = k_lobby;
        text.replace(text.find("VERSION"), 7, std::to_string(version));
        text.replace(text.find("MORE"), 4, more);
        return text;
    }

    platform::HttpResponse answer(const platform::HttpRequest& request) {
        const std::scoped_lock lock(mutex);
        requests.push_back(request);
        const std::string& url = request.url;
        const std::string bearer = "Bearer " + k_token;
        const auto has_header = [&](std::string_view name, std::string_view value) {
            for (const auto& [key, text] : request.headers) {
                if (key == name && text == value) {
                    return true;
                }
            }
            return false;
        };
        if (url.find("/v2/account/authenticate/device?create=true") != std::string::npos) {
            if (!has_header("Authorization", "Basic ZGVmYXVsdGtleTo=")) {
                return {401, R"({"message":"Server key invalid"})"};
            }
            return {200, "{\"token\":\"" + k_token + "\",\"refresh_token\":\"r\"}"};
        }
        if (url.find("/v2/rpc/dream_server_heartbeat?unwrap=true&http_key=secret%20key") !=
            std::string::npos) {
            return {200, R"({"payload":"{\"ok\":true}"})"};
        }
        if (url.find("/v2/rpc/dream_ban?unwrap=true&http_key=secret%20key") != std::string::npos) {
            return {200, R"({"player":"player-8","until":1})"};
        }
        // Ranked play (ADR 0131): a server reports, and asks for a rematch, with its HTTP key.
        if (url.find("/v2/rpc/dream_report_result?unwrap=true&http_key=secret%20key") !=
            std::string::npos) {
            if (body_of(request).find("player-11") != std::string::npos) {
                return {
                    500,
                    R"({"message":"/nakama/data/modules/dream.lua:990: No ranked match on this server is waiting for these players' result"})"};
            }
            return {
                200,
                R"({"mode":"duo","results":[)"
                R"({"player":{"id":"player-7","name":"Ana"},"score":3,)"
                R"("before":{"value":1500,"deviation":350,"volatility":0.06,"matches":0},)"
                R"("after":{"value":1662.31,"deviation":290.32,"volatility":0.06,"matches":1}},)"
                R"({"player":{"id":"player-9","name":"Ben"},"score":1,)"
                R"("before":{"value":1500,"deviation":350,"volatility":0.06,"matches":0},)"
                R"("after":{"value":1337.69,"deviation":290.32,"volatility":0.06,"matches":1}}]})"};
        }
        // Data kept for players (ADR 0150), as a server.
        if (url.find("/v2/rpc/dream_player_data_load?unwrap=true&http_key=secret%20key") !=
            std::string::npos) {
            // Lua writes an empty list as an object.
            return {200, R"({"entries":{}})"};
        }
        if (url.find("/v2/rpc/dream_player_data_save?unwrap=true&http_key=secret%20key") !=
            std::string::npos) {
            return {200, R"({"conflict":true,"entries":[{"player":"player-9","kind":"server",)"
                         R"("key":"coins","value":"12","version":"v7"}]})"};
        }
        if (url.find("/v2/rpc/dream_rematch?unwrap=true&http_key=secret%20key") !=
            std::string::npos) {
            return {200, R"({"mode":"duo"})"};
        }
        if (url.find("/v2/rpc/dream_hello?unwrap=true") != std::string::npos &&
            has_header("Authorization", "Bearer " + k_banned_token)) {
            return {200, R"({"id":"player-8","name":"Eve","banned":{"until":4102444800000,"reason":"Disconnected: invalid actions"}})"};
        }
        if (url.find("/v2/rpc/dream_server_heartbeat") != std::string::npos ||
            url.find("/v2/rpc/dream_ban") != std::string::npos ||
            url.find("/v2/rpc/dream_report_result") != std::string::npos ||
            url.find("/v2/rpc/dream_player_data") != std::string::npos ||
            url.find("/v2/rpc/dream_rematch") != std::string::npos) {
            return {401, R"({"message":"HTTP key invalid"})"};
        }
        // Finding a player again (ADR 0152): player-8 has the store accounts, and a code.
        const std::string other = "Bearer " + k_other_token;
        if (url.find("/v2/account/authenticate/") != std::string::npos) {
            const std::string body = body_of(request);
            if (url.find("/device?create=false") != std::string::npos &&
                body.find("dream-test-account-") == std::string::npos) {
                return {200, "{\"token\":\"" + k_token + "\"}"};
            }
            if (body.find("nobody") != std::string::npos) {
                return {404, R"({"message":"User account not found.","code":5})"};
            }
            return {200, "{\"token\":\"" +
                             (body.find("banned") != std::string::npos ? k_banned_token
                                                                       : k_other_token) +
                             "\"}"};
        }
        if (url.find("/v2/account/link/") != std::string::npos) {
            if (refuse_links) {
                return {401, R"({"message":"Could not authenticate Google profile.","code":16})"};
            }
            return account_in_use ? platform::HttpResponse{409, R"({"message":"in use","code":6})"}
                                  : platform::HttpResponse{200, "{}"};
        }
        if (url.find("/v2/rpc/dream_account_unlink?unwrap=true") != std::string::npos ||
            url.find("/v2/rpc/dream_account_delete?unwrap=true") != std::string::npos) {
            return {200, "{}"};
        }
        if (url.find("/v2/rpc/dream_account?unwrap=true") != std::string::npos) {
            return {200, R"({"accounts":["google","steam"],"recovery_code":true})"};
        }
        if (url.find("/v2/rpc/dream_recovery_code?unwrap=true") != std::string::npos) {
            return {200, R"({"code":"ABCD-EFGH-JKMN-PQRS"})"};
        }
        if (url.find("/v2/rpc/dream_hello?unwrap=true") != std::string::npos &&
            has_header("Authorization", other)) {
            return {200, R"({"id":"player-8","name":"Eve"})"};
        }
        if (!has_header("Authorization", bearer) && !has_header("Authorization", other)) {
            return {401, R"({"message":"Auth token invalid"})"};
        }
        if (refuse_sessions > 0) {
            --refuse_sessions;
            return {401, R"({"message":"Auth token invalid"})"};
        }
        if (url.find("/v2/rpc/dream_hello?unwrap=true") != std::string::npos) {
            return {200, R"({"id":"player-7","name":"Player-7"})"};
        }
        if (url.find("/v2/rpc/dream_find_match?unwrap=true") != std::string::npos) {
            return {200, R"({"status":"waiting"})"};
        }
        if (url.find("/v2/rpc/dream_match_status?unwrap=true") != std::string::npos) {
            if (status_calls_before_found-- > 0) {
                return {200, R"({"payload":"{\"status\":\"waiting\"}"})"};
            }
            return {200, R"({"status":"found","address":"203.0.113.5","port":27015,"key":"ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12"})"};
        }
        if (url.find("/v2/rpc/dream_cancel_match?unwrap=true") != std::string::npos) {
            return {200, "{}"};
        }
        if (url.find("/v2/rpc/dream_set_name?unwrap=true") != std::string::npos) {
            if (body_of(request).find("taken") != std::string::npos) {
                return {500, R"({"message":"/nakama/data/modules/dream.lua:333: Someone already has that name","code":13})"};
            }
            return {200, R"({"name":"Ana"})"};
        }
        if (url.find("/v2/rpc/dream_presence?unwrap=true") != std::string::npos) {
            return {200, R"({"friends":[{"id":"player-9","name":"Ben","state":"asked_you","activity":"online"},)"
                         R"({"id":"player-10","name":"Cy","state":"friend","activity":"lobby","lobby":"lobby-1"}],)"
                         R"("invites":[{"from":"player-10","name":"Cy","lobby":"lobby-1","code":"ABCDE"}]})"};
        }
        if (url.find("/v2/rpc/dream_lobby_create?unwrap=true") != std::string::npos) {
            return {200, R"({"lobby":)" + lobby(1, "") + "}"};
        }
        if (url.find("/v2/rpc/dream_lobby_status?unwrap=true") != std::string::npos) {
            ++lobby_status_calls;
            if (lobby_status_calls < 3) {
                return {200, R"({"lobby":)" + lobby(1, "") + R"(,"messages":[]})"};
            }
            if (relay_lobby) {
                return {200, R"({"lobby":)" + lobby(2, "") + R"(,"messages":[],)"
                             R"("match":{"status":"found","relay":"K7QX2","host":"player-7",)"
                             R"("key":"ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12"}})"};
            }
            return {200, R"({"lobby":)" +
                             lobby(2, R"(,{"id":"player-10","name":"Cy","ready":true})") +
                             R"(,"messages":[{"seq":1,"from":"player-10","name":"Cy","text":"hi"}],)"
                             R"("match":{"status":"found","address":"203.0.113.5","port":27015,)"
                             R"("key":"ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12"}})"};
        }
        if (url.find("/v2/rpc/dream_data_load?unwrap=true") != std::string::npos) {
            return {200, broken_data
                             ? R"({"entries":"none"})"
                             : R"({"entries":[{"player":"player-7","kind":"player","key":"deck",)"
                               R"("value":"[1,\"two\"]","version":"v1"},{"player":"player-7",)"
                               R"("kind":"server","key":"coins","value":"5","version":"v2"}]})"};
        }
        if (url.find("/v2/rpc/dream_data_save?unwrap=true") != std::string::npos) {
            return {200, R"({"entries":[{"player":"player-7","kind":"player","key":"deck",)"
                         R"("value":"[2]","version":"v3"}]})"};
        }
        if (url.find("/v2/rpc/dream_relay_ticket?unwrap=true") != std::string::npos) {
            if (relays) {
                return {200, R"({"ticket":"player-7.1900000000000.abcdef",)"
                             R"("address":"relay-eu.example.com","port":27100,"region":"europe"})"};
            }
            return {200, R"({"ticket":"player-7.1900000000000.abcdef"})"};
        }
        if (url.find("/v2/rpc/dream_match_history?unwrap=true") != std::string::npos) {
            return {
                200,
                R"({"matches":[{"mode":"duo","ended":1766000000000,"players":[)"
                R"({"player":{"id":"player-7","name":"Ana"},"score":3,)"
                R"("before":{"value":1500,"deviation":350,"volatility":0.06,"matches":0},)"
                R"("after":{"value":1662.31,"deviation":290.32,"volatility":0.06,"matches":1}}]}]})"};
        }
        if (url.find("/v2/rpc/dream_leaderboard?unwrap=true") != std::string::npos) {
            if (body_of(request).find("\"around\"") != std::string::npos) {
                // Before the player's first ranked match: Lua's empty table, an object.
                return {200, R"({"mode":"duo","entries":{}})"};
            }
            return {
                200,
                R"({"mode":"duo","entries":[)"
                R"({"rank":1,"player":{"id":"player-7","name":"Ana"},)"
                R"("rating":{"value":1662.31,"deviation":290.32,"volatility":0.06,"matches":1}},)"
                R"({"rank":2,"player":{"id":"player-9","name":"Ben"},)"
                R"("rating":{"value":1337.69,"deviation":290.32,"volatility":0.06,"matches":"x"}}]})"};
        }
        if (url.find("/v2/rpc/dream_lobby_") != std::string::npos ||
            url.find("_friend?unwrap=true") != std::string::npos) {
            return {200, "{}"};
        }
        return {404, R"({"message":"no such RPC"})"};
    }

    Sender sender() {
        return [this](const platform::HttpRequest& request) -> core::Result<platform::HttpResponse> {
            if (down) {
                return core::Error{core::ErrorCode::IoError, "Couldn't connect"};
            }
            return answer(request);
        };
    }

    std::size_t count(std::string_view part) {
        const std::scoped_lock lock(mutex);
        std::size_t found = 0;
        for (const platform::HttpRequest& request : requests) {
            found += request.url.find(part) != std::string::npos ? 1 : 0;
        }
        return found;
    }
};

// Polls until an event of `kind` arrives, or 5 seconds pass.
std::vector<Event> wait_for(OnlineService& service, EventKind kind) {
    std::vector<Event> events;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until) {
        service.poll(events);
        for (const Event& event : events) {
            if (event.kind == kind) {
                return events;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return events;
}

core::UserFiles no_files() {
    return {};
}

} // namespace

TEST_CASE("Signing in gives the player's id from the session") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.files = no_files(), .send = nakama.sender()}).has_value());
    service->sign_in();
    const std::vector<Event> events = wait_for(*service, EventKind::SignedIn);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().kind == EventKind::SignedIn);
    CHECK(events.back().player == "player-7");
    CHECK(events.back().player_name == "Player-7");
    CHECK(events.back().token == k_token);
    // Signing in, then asking the game's module who the player is, and whether they are banned.
    REQUIRE(nakama.requests.size() == 2);
    CHECK(nakama.requests[1].url.find("dream_hello") != std::string::npos);
    CHECK(nakama.requests[0].url.starts_with("http://nakama:7350/v2/"));
    const std::string body(reinterpret_cast<const char*>(nakama.requests[0].body.data()),
                           nakama.requests[0].body.size());
    CHECK(body.starts_with("{\"id\":\""));
}

TEST_CASE("A device's id that can't be read isn't replaced, which would make a new player") {
    FakeNakama nakama;
    core::ErrorCode code = core::ErrorCode::IoError;
    std::string written;
    const core::UserFiles files{
        .read = [&](std::string_view) -> core::Result<std::string> {
            return core::Error{code, "in use"};
        },
        .write = [&](std::string_view, std::string_view text) -> core::Result<void> {
            written = text;
            return {};
        }};
    CHECK_FALSE(make()->start({.files = files, .send = nakama.sender()}).has_value());
    CHECK(written.empty());
    // One that isn't there is made.
    code = core::ErrorCode::NotFound;
    CHECK(make()->start({.files = files, .send = nakama.sender()}).has_value());
    CHECK(written.size() == 32);
}

TEST_CASE("A wrong server key fails to sign in") {
    FakeNakama nakama;
    const auto service = make("server_key = \"other\"\n");
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->sign_in();
    const std::vector<Event> events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().message.find("Server key invalid") != std::string::npos);
}

TEST_CASE("A search signs in, waits, and finds the server") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->find_match("duo");
    const std::vector<Event> events = wait_for(*service, EventKind::MatchFound);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::SignedIn);
    CHECK(events[1].match.address == "203.0.113.5");
    CHECK(events[1].match.port == 27015);
    CHECK(events[1].match.server_key == "ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12");
    CHECK(nakama.count("dream_find_match") == 1);
    CHECK(nakama.count("dream_match_status") == 3);
}

TEST_CASE("An ended session is renewed once") {
    FakeNakama nakama;
    nakama.status_calls_before_found = 0;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->sign_in();
    REQUIRE(wait_for(*service, EventKind::SignedIn).size() == 1);
    {
        const std::scoped_lock lock(nakama.mutex);
        nakama.refuse_sessions = 1;
    }
    service->find_match("duo");
    const std::vector<Event> events = wait_for(*service, EventKind::MatchFound);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().kind == EventKind::MatchFound);
    CHECK(nakama.count("authenticate") == 2);
}

TEST_CASE("Sessions that are given and then refused end in a failure") {
    FakeNakama nakama;
    nakama.refuse_sessions = 1'000'000;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->sign_in();
    const std::vector<Event> events = wait_for(*service, EventKind::Failed);
    REQUIRE(events.size() == 1);
    CHECK(events.back().message.find("Signing in failed") != std::string::npos);
    CHECK(nakama.count("authenticate") == 1);
}

TEST_CASE("A search can be cancelled, and gives up in time") {
    FakeNakama nakama;
    nakama.status_calls_before_found = 1000;
    SUBCASE("cancelled") {
        const auto service = make();
        REQUIRE(service->start({.send = nakama.sender()}).has_value());
        service->find_match("duo");
        REQUIRE_FALSE(wait_for(*service, EventKind::SignedIn).empty());
        service->cancel_match();
        const std::vector<Event> events = wait_for(*service, EventKind::Cancelled);
        REQUIRE_FALSE(events.empty());
        CHECK(events.back().kind == EventKind::Cancelled);
        CHECK(nakama.count("dream_cancel_match") == 1);
    }
    SUBCASE("timed out") {
        const auto service = make("match_timeout_seconds = 0.3\n");
        REQUIRE(service->start({.send = nakama.sender()}).has_value());
        service->find_match("duo");
        const std::vector<Event> events = wait_for(*service, EventKind::Failed);
        REQUIRE_FALSE(events.empty());
        CHECK(events.back().message.find("No match") != std::string::npos);
        CHECK(nakama.count("dream_cancel_match") == 1);
    }
}

TEST_CASE("A network that is down fails the search") {
    FakeNakama nakama;
    nakama.down = true;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->find_match("duo");
    const std::vector<Event> events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().message.find("Couldn't connect") != std::string::npos);
}

TEST_CASE("A server says it is there with the HTTP key, and again when its players change") {
    FakeNakama nakama;
    const auto service = make("http_key = \"secret key\"\nheartbeat_seconds = 10\n");
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->offer_server({.id = "eu-1", .address = "server", .port = 27015, .server_key = "ab",
                           .mode = "duo"});
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (nakama.count("dream_server_heartbeat") < 1 && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    service->set_server_players(2);
    while (nakama.count("dream_server_heartbeat") < 2 && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(nakama.count("dream_server_heartbeat") == 2);
    const std::scoped_lock lock(nakama.mutex);
    const platform::HttpRequest& last = nakama.requests.back();
    const std::string body(reinterpret_cast<const char*>(last.body.data()), last.body.size());
    CHECK(body == R"({"id":"eu-1","address":"server","port":27015,"key":"ab","mode":"duo","players":2})");
    for (const auto& [name, value] : last.headers) {
        CHECK(name != "Authorization");
    }
}

TEST_CASE("Offering a server needs the HTTP key") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->offer_server({.id = "eu-1", .address = "server", .port = 27015, .mode = "duo"});
    const std::vector<Event> events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().message.find("http_key") != std::string::npos);
    CHECK(nakama.count("dream_server_heartbeat") == 0);
}

TEST_CASE("Nakama's address is needed") {
    static core::ModuleRegistry registry;
    REQUIRE(modules::register_online_services_nakama(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    CHECK_FALSE(
        registry.create<OnlineService>(std::vector<std::string>{"nakama"}, config).has_value());
}

TEST_CASE("Answers a broken or hostile server gives fail, or make sense") {
    FakeNakama nakama;
    std::mt19937 random(121);
    std::mutex mutex;
    // Each answer changed: bits flipped, cut short, or bytes put in or added.
    const auto sender = [&](const platform::HttpRequest& request)
        -> core::Result<platform::HttpResponse> {
        platform::HttpResponse response = nakama.answer(request);
        const std::scoped_lock lock(mutex);
        std::string& body = response.body;
        const auto any = [&random](std::size_t below) {
            return below == 0 ? std::size_t{0}
                              : std::uniform_int_distribution<std::size_t>(0, below - 1)(random);
        };
        switch (any(4)) {
        case 0:
            for (std::size_t i = 0, flips = 1 + any(3); i < flips && !body.empty(); ++i) {
                body[any(body.size())] ^= static_cast<char>(1u << any(8));
            }
            break;
        case 1:
            body.resize(any(body.size() + 1));
            break;
        case 2:
            body.insert(any(body.size() + 1), 1, static_cast<char>(any(256)));
            break;
        default:
            for (std::size_t i = 0, more = 1 + any(16); i < more; ++i) {
                body.push_back(static_cast<char>(any(256)));
            }
            break;
        }
        return response;
    };
    for (int round = 0; round < 60; ++round) {
        const auto service = make();
        REQUIRE(service->start({.send = sender}).has_value());
        service->find_match("duo");
        std::vector<Event> events;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        bool ended = false;
        while (!ended && std::chrono::steady_clock::now() < until) {
            service->poll(events);
            for (const Event& event : events) {
                ended = ended || event.kind == EventKind::MatchFound ||
                        event.kind == EventKind::Failed;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        for (const Event& event : events) {
            if (event.kind == EventKind::MatchFound && event.match.relay.empty()) {
                CHECK_FALSE(event.match.address.empty());
                CHECK(event.match.port > 0);
            }
            if (event.kind == EventKind::MatchFound && !event.match.relay.empty()) {
                CHECK(event.match.relay.size() == 5);
                CHECK(event.match.address.empty());
            }
            if (event.kind == EventKind::Failed) {
                CHECK_FALSE(event.message.empty());
            }
        }
        service->cancel_match();
    }
}

TEST_CASE("A match with nowhere to go, or a key that isn't one, fails") {
    for (const char* answer :
         {R"({"status":"found","address":"","port":27015})",
          R"({"status":"found","address":"203.0.113.5","port":0})",
          R"({"status":"found","address":"203.0.113.5","port":92551})",
          R"({"status":"found","address":"203.0.113.5","port":27015,"key":"not a key"})"}) {
        const std::string body = answer;
        const auto service = make();
        REQUIRE(service
                    ->start({.send = [&body](const platform::HttpRequest& request)
                                 -> core::Result<platform::HttpResponse> {
                                 if (request.url.find("authenticate") != std::string::npos) {
                                     return platform::HttpResponse{
                                         200, "{\"token\":\"" + k_token + "\"}"};
                                 }
                                 return platform::HttpResponse{200, body};
                             }})
                    .has_value());
        service->find_match("duo");
        const std::vector<Event> events = wait_for(*service, EventKind::Failed);
        REQUIRE_FALSE(events.empty());
        CHECK(events.back().kind == EventKind::Failed);
        CHECK(events.back().message.find("can't be used") != std::string::npos);
    }
}

namespace {

// Polls until `done` says so, or 5 seconds pass; gives every event seen.
template <typename Done> std::vector<Event> poll_until(OnlineService& service, Done done) {
    std::vector<Event> events;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until && !done(events)) {
        service.poll(events);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return events;
}

const Event* first(const std::vector<Event>& events, EventKind kind) {
    for (const Event& event : events) {
        if (event.kind == kind) {
            return &event;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("Names, friends and invites come from the module") {
    FakeNakama nakama;
    const auto service = make("presence_seconds = 0.05\n");
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    CHECK(service->social());
    service->set_name("taken");
    service->set_name("Ana");
    service->set_activity(Activity::Online);
    service->add_friend("Ben");
    // Presence, asked for on its own, may bring the invite before the friend is asked.
    const std::vector<Event> events =
        poll_until(*service, [&nakama](const std::vector<Event>& seen) {
            return first(seen, EventKind::NameSet) != nullptr &&
                   first(seen, EventKind::Invited) != nullptr &&
                   nakama.count("dream_add_friend") == 1;
        });
    REQUIRE(first(events, EventKind::Failed) != nullptr);
    // What the player reads, without where in the module it was raised.
    CHECK(first(events, EventKind::Failed)->message.find("Someone already has that name") !=
          std::string::npos);
    CHECK(first(events, EventKind::Failed)->message.find(".lua") == std::string::npos);
    REQUIRE(first(events, EventKind::NameSet) != nullptr);
    CHECK(first(events, EventKind::NameSet)->player_name == "Ana");
    REQUIRE(first(events, EventKind::FriendAsked) != nullptr);
    CHECK(first(events, EventKind::FriendAsked)->from.name == "Ben");
    REQUIRE(first(events, EventKind::FriendsChanged) != nullptr);
    const std::vector<Friend>& friends = first(events, EventKind::FriendsChanged)->friends;
    REQUIRE(friends.size() == 2);
    CHECK(friends[0].state == FriendState::AskedYou);
    CHECK(friends[1].activity == Activity::InLobby);
    CHECK(friends[1].lobby == "lobby-1");
    CHECK(first(events, EventKind::Invited)->lobby.code == "ABCDE");
    CHECK(nakama.count("dream_add_friend") == 1);
    // Asked once, even though presence answers the same each time.
    const std::vector<Event> later = poll_until(*service, [](const std::vector<Event>&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return true;
    });
    CHECK(first(later, EventKind::FriendAsked) == nullptr);
}

TEST_CASE("A lobby is followed until it starts its match") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->create_lobby(LobbyDesc{.mode = "duo"});
    service->set_ready(true);
    const std::vector<Event> events = poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::MatchFound) != nullptr;
    });
    REQUIRE(first(events, EventKind::LobbyChanged) != nullptr);
    CHECK(first(events, EventKind::LobbyChanged)->lobby.code == "ABCDE");
    REQUIRE(first(events, EventKind::LobbyMessage) != nullptr);
    CHECK(first(events, EventKind::LobbyMessage)->text == "hi");
    CHECK(first(events, EventKind::LobbyMessage)->from.name == "Cy");
    REQUIRE(first(events, EventKind::MatchFound) != nullptr);
    CHECK(first(events, EventKind::MatchFound)->match.port == 27015);
    std::size_t changes = 0;
    for (const Event& event : events) {
        changes += event.kind == EventKind::LobbyChanged ? 1 : 0;
    }
    // Version 1, then 2: an unchanged lobby isn't told again.
    CHECK(changes == 2);
    CHECK(nakama.count("dream_lobby_ready") == 1);
}

TEST_CASE("A lobby started on the relay gives its room, and tickets come from the module") {
    FakeNakama nakama;
    nakama.relay_lobby = true;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->create_lobby(LobbyDesc{.mode = "duo"});
    service->start_lobby_on_relay("K7QX2", std::string(64, 'a'));
    service->request_relay_ticket({}, {});
    const std::vector<Event> events = poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::MatchFound) != nullptr &&
               first(seen, EventKind::RelayTicket) != nullptr;
    });
    REQUIRE(first(events, EventKind::MatchFound) != nullptr);
    const Match& match = first(events, EventKind::MatchFound)->match;
    CHECK(match.relay == "K7QX2");
    CHECK(match.address.empty());
    CHECK(match.server_key.size() == 64);
    REQUIRE(first(events, EventKind::RelayTicket) != nullptr);
    CHECK(first(events, EventKind::RelayTicket)->token == "player-7.1900000000000.abcdef");
    // The room and key went to the module's lobby_start.
    bool sent = false;
    {
        const std::scoped_lock lock(nakama.mutex);
        for (const platform::HttpRequest& request : nakama.requests) {
            if (request.url.find("dream_lobby_start") != std::string::npos) {
                const std::string body = FakeNakama::body_of(request);
                sent = body.find("K7QX2") != std::string::npos &&
                       body.find(std::string(64, 'a')) != std::string::npos;
            }
        }
    }
    CHECK(sent);
}

TEST_CASE("A ticket says which relay to use, when the module hands them out") {
    FakeNakama nakama;
    nakama.relays = true;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->request_relay_ticket("europe", "E4KQ7");
    const std::vector<Event> events = poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::RelayTicket) != nullptr;
    });
    const Event* const ticket = first(events, EventKind::RelayTicket);
    REQUIRE(ticket != nullptr);
    CHECK(ticket->match.address == "relay-eu.example.com");
    CHECK(ticket->match.port == 27100);
    CHECK(ticket->text == "europe");
    // The region and room went to the module.
    bool sent = false;
    {
        const std::scoped_lock lock(nakama.mutex);
        for (const platform::HttpRequest& request : nakama.requests) {
            if (request.url.find("dream_relay_ticket") != std::string::npos) {
                const std::string body = FakeNakama::body_of(request);
                sent = body.find("europe") != std::string::npos &&
                       body.find("E4KQ7") != std::string::npos;
            }
        }
    }
    CHECK(sent);
}

TEST_CASE("A server learns who its players are, refuses the banned, and bans") {
    FakeNakama nakama;
    const auto service = make("http_key = \"secret key\"\n");
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->verify_player(1, k_token);
    service->verify_player(2, k_banned_token);
    service->verify_player(3, k_unknown_token);
    service->verify_player(4, "not a \"session\"");
    service->ban("player-8", "Disconnected: invalid actions", 10.0);
    service->ban("player-8", "Disconnected", -1.0);
    const std::vector<Event> events = poll_until(*service, [](const std::vector<Event>& seen) {
        return seen.size() >= 6;
    });
    REQUIRE(events.size() == 6);
    CHECK(events[0].kind == EventKind::PlayerVerified);
    CHECK(events[0].ticket == 1);
    CHECK(events[0].from.id == "player-7");
    CHECK(events[1].kind == EventKind::Banned);
    CHECK(events[1].ticket == 2);
    CHECK(events[1].from.id == "player-8");
    CHECK(events[1].message.find("Banned for") != std::string::npos);
    CHECK(events[1].message.find("invalid actions") != std::string::npos);
    CHECK(events[2].kind == EventKind::Failed);
    CHECK(events[2].ticket == 3);
    CHECK(events[3].kind == EventKind::Failed);
    CHECK(events[3].ticket == 4);
    CHECK(events[4].kind == EventKind::Banned);
    CHECK(events[4].ticket == 0);
    CHECK(events[4].from.id == "player-8");
    CHECK(events[5].kind == EventKind::Failed);
    CHECK(nakama.count("dream_ban") == 1);
    // A server verifies with the player's session, not one of its own.
    CHECK(nakama.count("authenticate") == 0);
}

TEST_CASE("Banning needs the HTTP key") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->ban("player-8", "cheating", 10.0);
    const std::vector<Event> events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().message.find("http_key") != std::string::npos);
    CHECK(nakama.count("dream_ban") == 0);
}

TEST_CASE("Social answers a broken or hostile server gives fail, or make sense") {
    std::mt19937 random(122);
    for (int round = 0; round < 40; ++round) {
        FakeNakama nakama;
        std::mutex mutex;
        const auto sender = [&](const platform::HttpRequest& request)
            -> core::Result<platform::HttpResponse> {
            platform::HttpResponse response = nakama.answer(request);
            const std::scoped_lock lock(mutex);
            std::string& body = response.body;
            const auto any = [&random](std::size_t below) {
                return below == 0 ? std::size_t{0}
                                  : std::uniform_int_distribution<std::size_t>(0, below - 1)(random);
            };
            switch (any(3)) {
            case 0:
                for (std::size_t i = 0, flips = 1 + any(4); i < flips && !body.empty(); ++i) {
                    body[any(body.size())] ^= static_cast<char>(1u << any(8));
                }
                break;
            case 1:
                body.resize(any(body.size() + 1));
                break;
            default:
                body.insert(any(body.size() + 1), 1, static_cast<char>(any(256)));
                break;
            }
            return response;
        };
        const auto service = make("presence_seconds = 0.05\nhttp_key = \"secret key\"\n");
        REQUIRE(service->start({.send = sender}).has_value());
        service->set_activity(Activity::Online);
        service->create_lobby(LobbyDesc{.mode = "duo"});
        service->verify_player(1, k_token);
        service->ban("player-8", "cheating", 5.0);
        service->request_relay_ticket({}, {});
        nakama.relay_lobby = round % 2 == 0;
        std::vector<Event> events;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        while (std::chrono::steady_clock::now() < until) {
            service->poll(events);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        for (const Event& event : events) {
            if (event.kind == EventKind::LobbyChanged) {
                CHECK(event.lobby.members.size() <= 64);
            }
            if (event.kind == EventKind::MatchFound) {
                CHECK_FALSE(event.match.address.empty());
                CHECK(event.match.port > 0);
            }
            if (event.kind == EventKind::Failed) {
                CHECK_FALSE(event.message.empty());
            }
        }
    }
}

TEST_CASE("A server reports a ranked result and asks for a rematch, with the HTTP key") {
    FakeNakama nakama;
    const auto service = make("http_key = \"secret key\"\n");
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    CHECK(service->ranked());
    service->offer_server(
        Server{.id = "server-1", .address = "203.0.113.5", .port = 27015, .mode = "duo@1.0"});
    const std::vector<Score> scores{{.player = "player-7", .score = 3},
                                    {.player = "player-9", .score = 1}};
    service->report_result(scores);
    std::vector<Event> events = wait_for(*service, EventKind::ResultRecorded);
    REQUIRE_FALSE(events.empty());
    const Event& recorded = events.back();
    REQUIRE(recorded.kind == EventKind::ResultRecorded);
    CHECK(recorded.text == "duo");
    REQUIRE(recorded.results.size() == 2);
    CHECK(recorded.results[0].player == Player{.id = "player-7", .name = "Ana"});
    CHECK(recorded.results[0].score == 3);
    CHECK(recorded.results[0].before.value == doctest::Approx(1500.0));
    CHECK(recorded.results[0].after.value == doctest::Approx(1662.31));
    CHECK(recorded.results[1].after.matches == 1);
    {
        const std::scoped_lock lock(nakama.mutex);
        bool sent = false;
        for (const platform::HttpRequest& request : nakama.requests) {
            if (request.url.find("dream_report_result") != std::string::npos) {
                sent = FakeNakama::body_of(request) ==
                       R"({"server":"server-1","scores":[{"player":"player-7","score":3},)"
                       R"({"player":"player-9","score":1}]})";
            }
        }
        CHECK(sent);
    }

    const std::vector<std::string> players{"player-7", "player-9"};
    service->request_rematch(players);
    events = wait_for(*service, EventKind::RematchReady);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().kind == EventKind::RematchReady);
    CHECK(events.back().text == "duo");

    // The module's refusal, without where in Lua it was raised.
    const std::vector<Score> others{{.player = "player-7", .score = 3},
                                    {.player = "player-11", .score = 1}};
    service->report_result(others);
    events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().message.find("No ranked match on this server") != std::string::npos);
    CHECK(events.back().message.find(".lua") == std::string::npos);
}

TEST_CASE("A player's data is loaded and saved through the module") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    CHECK(service->player_data());
    service->load_data(4, std::vector<std::string>{"deck", "coins"});
    std::vector<Event> events = wait_for(*service, EventKind::DataLoaded);
    REQUIRE_FALSE(events.empty());
    REQUIRE(events.back().kind == EventKind::DataLoaded);
    CHECK(events.back().ticket == 4);
    CHECK(events.back().from.id == "player-7");
    REQUIRE(events.back().data.size() == 2);
    DataEntry deck = events.back().data[0];
    CHECK(deck.kind == DataKind::Player);
    CHECK(deck.value == "[1,\"two\"]");
    CHECK(deck.version == "v1");
    CHECK(events.back().data[1].kind == DataKind::Server);

    deck.value = "[2]";
    service->save_data(5, std::vector{deck});
    events = wait_for(*service, EventKind::DataSaved);
    REQUIRE_FALSE(events.empty());
    REQUIRE(events.back().kind == EventKind::DataSaved);
    CHECK(events.back().data.at(0).version == "v3");
    {
        const std::scoped_lock lock(nakama.mutex);
        CHECK(FakeNakama::body_of(nakama.requests.back()) ==
              R"({"entries":[{"player":"player-7","key":"deck","value":"[2]","version":"v1"}]})");
        nakama.broken_data = true;
    }

    // What a player can't save isn't sent, and an answer without entries isn't one.
    deck.kind = DataKind::Server;
    service->save_data(6, std::vector{deck});
    events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().ticket == 6);
    service->load_data(7, {});
    events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().ticket == 7);
}

TEST_CASE("A server gives players data with the HTTP key, and hears of conflicts") {
    FakeNakama nakama;
    const auto service = make("http_key = \"secret key\"\n");
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->load_player_data(1, "player-9", {});
    std::vector<Event> events = wait_for(*service, EventKind::DataLoaded);
    REQUIRE_FALSE(events.empty());
    REQUIRE(events.back().kind == EventKind::DataLoaded);
    CHECK(events.back().from.id == "player-9");
    CHECK(events.back().data.empty());
    const std::vector<DataEntry> coins{
        {.player = "player-9", .kind = DataKind::Server, .key = "coins", .value = "5"}};
    service->save_player_data(2, coins);
    events = wait_for(*service, EventKind::DataConflict);
    REQUIRE_FALSE(events.empty());
    REQUIRE(events.back().kind == EventKind::DataConflict);
    CHECK(events.back().ticket == 2);
    CHECK(events.back().data.at(0).value == "12");

    const auto keyless = make();
    REQUIRE(keyless->start({.send = nakama.sender()}).has_value());
    keyless->save_player_data(3, coins);
    events = wait_for(*keyless, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().ticket == 3);
    CHECK(events.back().message.find("http_key") != std::string::npos);
}

TEST_CASE("Reporting a result needs the HTTP key") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    const std::vector<Score> scores{{.player = "player-7", .score = 3}};
    service->report_result(scores);
    const std::vector<Event> events = wait_for(*service, EventKind::Failed);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().message.find("http_key") != std::string::npos);
    CHECK(nakama.count("dream_report_result") == 0);
}

TEST_CASE("A player reads their match history and the leaderboard") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->request_match_history(5);
    std::vector<Event> events = wait_for(*service, EventKind::MatchHistory);
    REQUIRE_FALSE(events.empty());
    REQUIRE(events.back().kind == EventKind::MatchHistory);
    REQUIRE(events.back().history.size() == 1);
    CHECK(events.back().history[0].mode == "duo");
    CHECK(events.back().history[0].ended_ms == 1766000000000);
    CHECK(events.back().history[0].players[0].after.value == doctest::Approx(1662.31));

    service->request_leaderboard("duo", LeaderboardRange::Top, 10);
    events = wait_for(*service, EventKind::LeaderboardFound);
    REQUIRE_FALSE(events.empty());
    const Event& top = events.back();
    REQUIRE(top.kind == EventKind::LeaderboardFound);
    CHECK(top.text == "duo");
    REQUIRE(top.leaderboard.size() == 2);
    CHECK(top.leaderboard[0].rank == 1);
    CHECK(top.leaderboard[0].player.name == "Ana");
    CHECK(top.leaderboard[1].rating.value == doctest::Approx(1337.69));
    // A field that isn't a number reads as nothing.
    CHECK(top.leaderboard[1].rating.matches == 0);

    service->request_leaderboard("duo", LeaderboardRange::AroundMe, 10);
    events = wait_for(*service, EventKind::LeaderboardFound);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().leaderboard.empty());
}

// The realtime socket (ADR 0133) ------------------------------------------------------------------

namespace {

// A socket whose messages the test sends, as Nakama's would arrive.
class FakeSocket final : public platform::WebSocket {
public:
    core::Result<void> send_text(std::string_view text) override {
        const std::scoped_lock lock(m_mutex);
        if (m_closed) {
            return core::Error{core::ErrorCode::IoError, "closed"};
        }
        m_sent.emplace_back(text);
        return {};
    }

    core::Result<std::string> receive() override {
        std::unique_lock lock(m_mutex);
        m_ready.wait(lock, [this] { return m_closed || !m_inbox.empty(); });
        if (!m_inbox.empty()) {
            std::string message = std::move(m_inbox.front());
            m_inbox.erase(m_inbox.begin());
            return message;
        }
        return core::Error{core::ErrorCode::IoError, "The WebSocket is closed"};
    }

    void close() override {
        {
            const std::scoped_lock lock(m_mutex);
            m_closed = true;
        }
        m_ready.notify_all();
    }

    void deliver(std::string message) {
        {
            const std::scoped_lock lock(m_mutex);
            m_inbox.push_back(std::move(message));
        }
        m_ready.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::vector<std::string> m_inbox;
    std::vector<std::string> m_sent;
    bool m_closed = false;
};

// Opens fake sockets, keeping the last, or refuses as a platform without them would.
struct FakeSockets {
    std::mutex mutex;
    std::vector<std::string> urls;
    std::shared_ptr<FakeSocket> last;
    bool refuse = false;

    SocketOpener opener() {
        return [this](const platform::WebSocketRequest& request)
                   -> core::Result<std::unique_ptr<platform::WebSocket>> {
            const std::scoped_lock lock(mutex);
            urls.push_back(request.url);
            if (refuse) {
                return core::Error{core::ErrorCode::IoError, "This platform can't open WebSockets"};
            }
            // The service owns the socket; the test keeps a way to it, which outlives neither.
            auto socket = std::make_unique<FakeSocket>();
            last = std::shared_ptr<FakeSocket>(socket.get(), [](FakeSocket*) {});
            return std::unique_ptr<platform::WebSocket>(std::move(socket));
        };
    }

    std::shared_ptr<FakeSocket> current() {
        const std::scoped_lock lock(mutex);
        return last;
    }

    std::size_t opened() {
        const std::scoped_lock lock(mutex);
        return urls.size();
    }
};

// A notification as Nakama's socket sends it, with JSON format: content is text.
std::string notification(int code, std::string_view content) {
    return std::format(R"({{"notifications":{{"notifications":[{{"id":"n1","subject":"s",)"
                       R"("content":{},"code":{},"persistent":false}}]}}}})",
                       core::json_string(content), code);
}

bool wait_until(const std::function<bool()>& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until) {
        if (done()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
}

} // namespace

TEST_CASE(
    "A signed-in player keeps the realtime socket open, and its notifications arrive at once") {
    FakeNakama nakama;
    FakeSockets sockets;
    // While the socket is open, the lobby is asked for only every 30 seconds.
    const auto service = make("realtime_poll_seconds = 30\npresence_seconds = 30\n");
    REQUIRE(service->start({.send = nakama.sender(), .open_socket = sockets.opener()}).has_value());
    CHECK_FALSE(service->realtime());
    service->set_activity(Activity::Online);
    service->create_lobby(LobbyDesc{.mode = "duo"});
    REQUIRE(wait_until([&] { return service->realtime(); }));
    {
        const std::scoped_lock lock(sockets.mutex);
        REQUIRE(sockets.urls.size() == 1);
        CHECK(sockets.urls[0] ==
              "ws://nakama:7350/ws?lang=en&status=false&format=json&token=" + k_token);
    }
    poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::LobbyChanged) != nullptr;
    });
    // What changed while it opened was asked for once; then the socket tells.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const std::size_t polls = nakama.count("dream_lobby_status");
    const std::size_t presences = nakama.count("dream_presence");

    sockets.current()->deliver(notification(
        101, R"({"lobby":)" +
                 FakeNakama::lobby(7, R"(,{"id":"player-10","name":"Cy","ready":false})") +
                 R"(,"messages":[{"seq":5,"from":"player-10","name":"Cy","text":"fast"}]})"));
    std::vector<Event> events = poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::LobbyMessage) != nullptr;
    });
    REQUIRE(first(events, EventKind::LobbyChanged) != nullptr);
    CHECK(first(events, EventKind::LobbyChanged)->lobby.members.size() == 2);
    REQUIRE(first(events, EventKind::LobbyMessage) != nullptr);
    CHECK(first(events, EventKind::LobbyMessage)->text == "fast");

    // An older lobby, crossing a newer one, and another lobby's, change nothing.
    sockets.current()->deliver(notification(101, R"({"lobby":)" + FakeNakama::lobby(6, "") + "}"));
    std::string other = FakeNakama::lobby(9, "");
    other.replace(other.find("lobby-1"), 7, "lobby-2");
    sockets.current()->deliver(notification(101, R"({"lobby":)" + other + "}"));
    // A word that friends changed asks for them at once.
    sockets.current()->deliver(notification(102, "{}"));
    REQUIRE(wait_until([&] { return nakama.count("dream_presence") > presences; }));
    events = poll_until(*service, [](const std::vector<Event>&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return true;
    });
    CHECK(first(events, EventKind::LobbyChanged) == nullptr);
    CHECK(nakama.count("dream_lobby_status") == polls);

    // A started lobby gives its match once, even when an older lobby, without the match, arrives
    // between two that have it.
    const std::string match =
        R"(,"match":{"status":"found","address":"203.0.113.5","port":27015,)"
        R"("key":"ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12"}})";
    sockets.current()->deliver(
        notification(101, R"({"lobby":)" + FakeNakama::lobby(10, "") + match));
    sockets.current()->deliver(notification(101, R"({"lobby":)" + FakeNakama::lobby(8, "") + "}"));
    sockets.current()->deliver(
        notification(101, R"({"lobby":)" + FakeNakama::lobby(10, "") + match));
    events = poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::MatchFound) != nullptr;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    service->poll(events);
    std::size_t found = 0;
    for (const Event& event : events) {
        found += event.kind == EventKind::MatchFound ? 1 : 0;
    }
    CHECK(found == 1);
}

TEST_CASE("A realtime socket that closes opens again, with the lobby asked for meanwhile") {
    FakeNakama nakama;
    FakeSockets sockets;
    const auto service = make("realtime_poll_seconds = 30\n");
    REQUIRE(service->start({.send = nakama.sender(), .open_socket = sockets.opener()}).has_value());
    service->create_lobby(LobbyDesc{.mode = "duo"});
    REQUIRE(wait_until([&] { return service->realtime(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const std::size_t polls = nakama.count("dream_lobby_status");
    sockets.current()->close();
    REQUIRE(wait_until([&] { return !service->realtime(); }));
    // Asked for each poll_seconds, 0.05 here, until the socket opens again a second later.
    REQUIRE(wait_until([&] { return nakama.count("dream_lobby_status") >= polls + 3; }));
    REQUIRE(wait_until([&] { return sockets.opened() == 2 && service->realtime(); }));
}

TEST_CASE("Without a realtime socket, changes are asked for as before") {
    FakeNakama nakama;
    FakeSockets sockets;
    sockets.refuse = true;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender(), .open_socket = sockets.opener()}).has_value());
    service->create_lobby(LobbyDesc{.mode = "duo"});
    const std::vector<Event> events = poll_until(*service, [](const std::vector<Event>& seen) {
        return first(seen, EventKind::MatchFound) != nullptr;
    });
    CHECK(first(events, EventKind::MatchFound) != nullptr);
    CHECK_FALSE(service->realtime());
    CHECK(sockets.opened() >= 1);

    // Turned off, it isn't tried.
    FakeSockets unused;
    const auto off = make("realtime = false\n");
    REQUIRE(off->start({.send = nakama.sender(), .open_socket = unused.opener()}).has_value());
    off->sign_in();
    wait_for(*off, EventKind::SignedIn);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(unused.opened() == 0);
}

TEST_CASE("A dedicated server, which never signs in as a player, opens no realtime socket") {
    FakeNakama nakama;
    FakeSockets sockets;
    const auto service = make("http_key = \"secret key\"\nheartbeat_seconds = 0.05\n");
    REQUIRE(service->start({.send = nakama.sender(), .open_socket = sockets.opener()}).has_value());
    service->offer_server(
        Server{.id = "s1", .address = "203.0.113.5", .port = 27015, .mode = "duo"});
    REQUIRE(wait_until([&] { return nakama.count("dream_server_heartbeat") >= 2; }));
    CHECK(sockets.opened() == 0);
}

TEST_CASE("Realtime settings are checked") {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_online_services_nakama(registry).has_value();
    REQUIRE(registered);
    for (const char* bad : {"realtime = 3\n", "realtime_poll_seconds = 0\n"}) {
        const core::Config config =
            core::Config::parse(std::string("[online_services.nakama]\nurl = \"http://n\"\n") + bad)
                .value();
        CHECK_FALSE(
            registry.create<OnlineService>(std::vector<std::string>{"nakama"}, config).has_value());
    }
}

namespace {

// The user folder, which the worker thread writes to as well.
struct SharedFiles {
    std::mutex mutex;
    std::string device = "device-of-player-7";
    bool full = false;

    core::UserFiles user_files() {
        return {.read = [this](std::string_view) -> core::Result<std::string> {
                    const std::scoped_lock lock(mutex);
                    return device;
                },
                .write = [this](std::string_view, std::string_view text) -> core::Result<void> {
                    const std::scoped_lock lock(mutex);
                    if (full) {
                        return core::Error{core::ErrorCode::IoError, "The disk is full"};
                    }
                    device = std::string(text);
                    return {};
                }};
    }
    std::string kept() {
        const std::scoped_lock lock(mutex);
        return device;
    }
};

std::string last_body(FakeNakama& nakama, std::string_view part) {
    const std::scoped_lock lock(nakama.mutex);
    for (auto request = nakama.requests.rbegin(); request != nakama.requests.rend(); ++request) {
        if (request->url.find(part) != std::string::npos) {
            return FakeNakama::body_of(*request);
        }
    }
    return {};
}

// Others may come after it: in a lobby, what changed there is asked for all the time.
Event last_of(const std::vector<Event>& events, EventKind kind) {
    const auto last = std::ranges::find(events.rbegin(), events.rend(), kind, &Event::kind);
    REQUIRE(last != events.rend());
    return *last;
}

} // namespace

TEST_CASE("A player's accounts are read, linked and unlinked") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    CHECK(service->accounts());
    service->request_accounts();
    const Event found =
        last_of(wait_for(*service, EventKind::AccountsFound), EventKind::AccountsFound);
    CHECK(found.accounts.accounts == std::vector<std::string>{"google", "steam"});
    CHECK(found.accounts.recovery_code);

    service->link_account({.account = "google", .token = "a \"code\""});
    CHECK(last_of(wait_for(*service, EventKind::AccountLinked), EventKind::AccountLinked).text ==
          "google");
    CHECK(last_body(nakama, "/v2/account/link/google") == R"({"token":"a \"code\""})");
    service->link_account({.account = "steam", .token = "0a"});
    (void)wait_for(*service, EventKind::AccountLinked);
    CHECK(last_body(nakama, "/v2/account/link/steam") ==
          R"({"account":{"token":"0a"},"sync":false})");
    service->link_account({.account = "game_center",
                           .details = {{"player_id", "p"},
                                       {"bundle_id", "b"},
                                       {"timestamp_seconds", "12"},
                                       {"salt", "s"},
                                       {"signature", "g"},
                                       {"public_key_url", "u"}}});
    (void)wait_for(*service, EventKind::AccountLinked);
    CHECK(last_body(nakama, "/v2/account/link/gamecenter") ==
          R"({"player_id":"p","bundle_id":"b","timestamp_seconds":"12","salt":"s",)"
          R"("signature":"g","public_key_url":"u"})");

    nakama.account_in_use = true;
    service->link_account({.account = "google", .token = "t"});
    CHECK(last_of(wait_for(*service, EventKind::AccountInUse), EventKind::AccountInUse).text ==
          "google");
    nakama.account_in_use = false;
    // A proof Nakama refuses is sent once: it isn't taken for a session that ended.
    nakama.refuse_links = true;
    const std::size_t before = nakama.count("/v2/account/link/google");
    service->link_account({.account = "google", .token = "t"});
    CHECK(last_of(wait_for(*service, EventKind::Failed), EventKind::Failed)
              .message.find("Google profile") != std::string::npos);
    CHECK(nakama.count("/v2/account/link/google") == before + 1);

    service->unlink_account("google");
    (void)last_of(wait_for(*service, EventKind::AccountUnlinked), EventKind::AccountUnlinked);
    CHECK(last_body(nakama, "dream_account_unlink") == R"({"account":"google"})");
    service->request_recovery_code();
    CHECK(last_of(wait_for(*service, EventKind::RecoveryCode), EventKind::RecoveryCode).text ==
          "ABCD-EFGH-JKMN-PQRS");
}

TEST_CASE("Proofs that aren't any are refused before they are sent") {
    FakeNakama nakama;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    for (const player_account::Proof& proof :
         {player_account::Proof{}, player_account::Proof{.account = "google"},
          player_account::Proof{.account = "../rpc", .token = "t"},
          player_account::Proof{.account = "game_center", .token = "t"},
          player_account::Proof{.account = "test", .token = "ana"},
          player_account::Proof{.account = "google", .token = std::string(20'000, 'a')}}) {
        service->link_account(proof);
        (void)last_of(wait_for(*service, EventKind::Failed), EventKind::Failed);
        service->sign_in_with(proof);
        (void)last_of(wait_for(*service, EventKind::Failed), EventKind::Failed);
    }
    CHECK(nakama.count("/v2/account/") == 0);

    // Made-up accounts only where the settings take them.
    const auto tests = make("test_accounts = true\n");
    REQUIRE(tests->start({.send = nakama.sender()}).has_value());
    tests->sign_in_with({.account = "test", .token = "ana"});
    CHECK(last_of(wait_for(*tests, EventKind::SignedIn), EventKind::SignedIn).player == "player-8");
}

TEST_CASE("Signing in as another player makes the device theirs") {
    FakeNakama nakama;
    SharedFiles files;
    const auto service = make();
    REQUIRE(service->start({.files = files.user_files(), .send = nakama.sender()}).has_value());
    service->sign_in();
    CHECK(last_of(wait_for(*service, EventKind::SignedIn), EventKind::SignedIn).player ==
          "player-7");
    service->create_lobby({.mode = "duo"});
    (void)wait_for(*service, EventKind::LobbyChanged);

    // Nobody, someone banned, and a full disk change nothing.
    service->sign_in_with({.account = "google", .token = "nobody"});
    CHECK(last_of(wait_for(*service, EventKind::NoSuchPlayer), EventKind::NoSuchPlayer).text ==
          "google");
    service->sign_in_with_code(" - ");
    (void)last_of(wait_for(*service, EventKind::NoSuchPlayer), EventKind::NoSuchPlayer);
    service->sign_in_with({.account = "google", .token = "banned"});
    CHECK(
        last_of(wait_for(*service, EventKind::Failed), EventKind::Failed).message.find("Banned") !=
        std::string::npos);
    files.full = true;
    service->sign_in_with({.account = "google", .token = "eve"});
    CHECK(last_of(wait_for(*service, EventKind::Failed), EventKind::Failed)
              .message.find("disk is full") != std::string::npos);
    files.full = false;
    CHECK(files.kept() == "device-of-player-7");
    CHECK(nakama.count("dream_lobby_leave") == 0);

    service->sign_in_with_code("abcd efgh");
    const std::vector<Event> events = wait_for(*service, EventKind::SignedIn);
    const Event now = last_of(events, EventKind::SignedIn);
    CHECK(now.player == "player-8");
    CHECK(now.player_name == "Eve");
    CHECK(now.token == k_other_token);
    CHECK(
        std::ranges::any_of(events, [](const Event& e) { return e.kind == EventKind::LobbyLeft; }));
    CHECK(nakama.count("dream_lobby_leave") == 1);
    CHECK(last_body(nakama, "authenticate/custom") == R"({"id":"recovery:abcd efgh"})");
    CHECK(files.kept() != "device-of-player-7");
    CHECK(last_body(nakama, "/v2/account/link/device") == "{\"id\":\"" + files.kept() + "\"}");

    // Again as the same player: nothing to change.
    const std::size_t links = nakama.count("/v2/account/link/device");
    service->sign_in_with_code("abcd efgh");
    CHECK(last_of(wait_for(*service, EventKind::SignedIn), EventKind::SignedIn).player ==
          "player-8");
    CHECK(nakama.count("/v2/account/link/device") == links);
}

TEST_CASE("Deleting the player ends everything of theirs, and makes nobody new") {
    FakeNakama nakama;
    SharedFiles files;
    const auto service = make("presence_seconds = 0.05\n");
    REQUIRE(service->start({.files = files.user_files(), .send = nakama.sender()}).has_value());
    service->set_activity(Activity::Online);
    (void)wait_for(*service, EventKind::FriendsChanged);
    service->delete_player();
    (void)wait_for(*service, EventKind::PlayerDeleted);
    CHECK(nakama.count("dream_account_delete") == 1);
    CHECK(files.kept() != "device-of-player-7");
    const std::size_t signed_in = nakama.count("create=true");
    // The game goes on saying what the player does, which makes no new one.
    service->set_activity(Activity::Online);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    CHECK(nakama.count("create=true") == signed_in);
    service->sign_in();
    CHECK(std::ranges::any_of(wait_for(*service, EventKind::SignedIn),
                              [](const Event& e) { return e.kind == EventKind::SignedIn; }));
    CHECK(last_body(nakama, "create=true") == "{\"id\":\"" + files.kept() + "\"}");
}
