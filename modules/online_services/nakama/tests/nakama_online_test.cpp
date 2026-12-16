#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <doctest/doctest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <ostream> // Needed for doctest to print std::string.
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

// Answers as Nakama and the game's module would, and keeps what was asked.
struct FakeNakama {
    std::mutex mutex;
    std::vector<platform::HttpRequest> requests;
    int status_calls_before_found = 2;
    int refuse_sessions = 0;
    bool down = false;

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
        if (url.find("/v2/rpc/dream_server_heartbeat") != std::string::npos) {
            return {401, R"({"message":"HTTP key invalid"})"};
        }
        if (!has_header("Authorization", bearer)) {
            return {401, R"({"message":"Auth token invalid"})"};
        }
        if (refuse_sessions > 0) {
            --refuse_sessions;
            return {401, R"({"message":"Auth token invalid"})"};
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
    REQUIRE(nakama.requests.size() == 1);
    CHECK(nakama.requests[0].url.starts_with("http://nakama:7350/v2/"));
    const std::string body(reinterpret_cast<const char*>(nakama.requests[0].body.data()),
                           nakama.requests[0].body.size());
    CHECK(body.starts_with("{\"id\":\""));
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
    nakama.refuse_sessions = 1;
    nakama.status_calls_before_found = 0;
    const auto service = make();
    REQUIRE(service->start({.send = nakama.sender()}).has_value());
    service->find_match("duo");
    const std::vector<Event> events = wait_for(*service, EventKind::MatchFound);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().kind == EventKind::MatchFound);
    CHECK(nakama.count("authenticate") == 2);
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
            if (event.kind == EventKind::MatchFound) {
                CHECK_FALSE(event.match.address.empty());
                CHECK(event.match.port > 0);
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
