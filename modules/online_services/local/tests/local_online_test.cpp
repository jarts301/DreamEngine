#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/online_services/online_services.h"

#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_online_services_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::online_services;

namespace {

std::unique_ptr<OnlineService> make(std::string_view settings = "") {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_online_services_local(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse(settings).value();
    auto created = registry.create<OnlineService>(std::vector<std::string>{"local"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

struct Files {
    std::map<std::string, std::string, std::less<>> stored;
    core::UserFiles user_files() {
        return {
            .read = [this](std::string_view path) -> core::Result<std::string> {
                const auto found = stored.find(path);
                if (found == stored.end()) {
                    return core::Error{core::ErrorCode::NotFound, "none"};
                }
                return found->second;
            },
            .write = [this](std::string_view path, std::string_view text) -> core::Result<void> {
                stored[std::string(path)] = std::string(text);
                return {};
            },
        };
    }
};

std::vector<Event> poll(OnlineService& service) {
    std::vector<Event> events;
    service.poll(events);
    return events;
}

} // namespace

TEST_CASE("Signing in keeps the device's id, so the player is the same next time") {
    Files files;
    std::string first;
    {
        const auto service = make();
        REQUIRE(service->start({.files = files.user_files()}).has_value());
        service->sign_in();
        const std::vector<Event> events = poll(*service);
        REQUIRE(events.size() == 1);
        CHECK(events[0].kind == EventKind::SignedIn);
        first = events[0].player;
        CHECK(first.starts_with("local-"));
    }
    const auto again = make();
    REQUIRE(again->start({.files = files.user_files()}).has_value());
    again->sign_in();
    CHECK(poll(*again)[0].player == first);

    // Another device file is another player.
    const auto other = make();
    REQUIRE(other->start({.files = files.user_files(), .device_file = "other.txt"}).has_value());
    other->sign_in();
    CHECK(poll(*other)[0].player != first);
}

TEST_CASE("Matchmaking hands out the server offered in the program, of the mode asked") {
    Files files;
    const auto server = make();
    REQUIRE(server->start({.files = files.user_files(), .device_file = "s.txt"}).has_value());
    server->offer_server({.id = "one", .address = "127.0.0.1", .port = 27200,
                          .server_key = "ab", .mode = "duo"});

    const auto player = make();
    REQUIRE(player->start({.files = files.user_files()}).has_value());
    player->find_match("duo");
    std::vector<Event> events = poll(*player);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == EventKind::SignedIn);
    CHECK(events[1].kind == EventKind::MatchFound);
    CHECK(events[1].match.address == "127.0.0.1");
    CHECK(events[1].match.port == 27200);
    CHECK(events[1].match.server_key == "ab");

    player->find_match("trio");
    events = poll(*player);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Failed);
}

TEST_CASE("Without an offered server, matchmaking hands out the configured one") {
    const auto player =
        make("[online_services.local]\naddress = \"10.0.0.5\"\nport = 27015\nserver_key = \"cd\"");
    REQUIRE(player->start({}).has_value());
    player->find_match("duo");
    const std::vector<Event> events = poll(*player);
    REQUIRE(events.size() == 2);
    CHECK(events[1].match.address == "10.0.0.5");
    CHECK(events[1].match.server_key == "cd");
}

TEST_CASE("A search can be cancelled before it is answered") {
    const auto player = make("[online_services.local]\naddress = \"10.0.0.5\"\nport = 1");
    REQUIRE(player->start({}).has_value());
    player->sign_in();
    (void)poll(*player);
    player->find_match("duo");
    player->cancel_match();
    const std::vector<Event> events = poll(*player);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == EventKind::Cancelled);
}

TEST_CASE("A bad port is refused") {
    static core::ModuleRegistry registry;
    REQUIRE(modules::register_online_services_local(registry).has_value());
    const core::Config config =
        core::Config::parse("[online_services.local]\naddress = \"a\"\nport = 0").value();
    CHECK_FALSE(registry.create<OnlineService>(std::vector<std::string>{"local"}, config)
                    .has_value());
}
