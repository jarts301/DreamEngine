#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/player_account/player_account.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_player_account_local(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::player_account;

namespace {

core::Result<core::CreatedModule<PlayerAccountService>> make(std::string_view settings) {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_player_account_local(registry).has_value();
    REQUIRE(registered);
    return registry.create<PlayerAccountService>(
        std::vector<std::string>{"local"},
        core::Config::parse("[player_account.local]\n" + std::string(settings)).value());
}

Event ask(PlayerAccountService& service, Ask how) {
    service.request_proof(how);
    std::vector<Event> events;
    service.poll(events);
    REQUIRE(events.size() == 1);
    return events[0];
}

} // namespace

TEST_CASE("The local account proves the name in its settings") {
    auto made = make("name = \"ana\"");
    REQUIRE(made.has_value());
    PlayerAccountService& service = *made.value().instance;
    REQUIRE(service.start().has_value());
    CHECK(service.available());
    CHECK(service.account() == k_test);
    const Event event = ask(service, Ask::Silently);
    CHECK(event.kind == EventKind::Proved);
    CHECK(event.proof.account == "test");
    CHECK(event.proof.token == "ana");
    CHECK(event.name == "ana");
}

TEST_CASE("A player signed out of the local account is asked first, and may refuse") {
    auto made = make("signed_in = false");
    REQUIRE(made.has_value());
    CHECK(ask(*made.value().instance, Ask::Silently).kind == EventKind::Cancelled);
    CHECK(ask(*made.value().instance, Ask::Player).kind == EventKind::Proved);
    CHECK(ask(*made.value().instance, Ask::Silently).kind == EventKind::Proved);

    auto refuses = make("signed_in = false\ncancel = true");
    REQUIRE(refuses.has_value());
    CHECK(ask(*refuses.value().instance, Ask::Player).kind == EventKind::Cancelled);

    auto fails = make("fail = true");
    REQUIRE(fails.has_value());
    CHECK(ask(*fails.value().instance, Ask::Player).kind == EventKind::Failed);
}

TEST_CASE("The local account's settings are checked") {
    CHECK_FALSE(make("name = \"a b\"").has_value());
    CHECK_FALSE(make("name = \"\"").has_value());
    CHECK_FALSE(make("fail = 1").has_value());
}
