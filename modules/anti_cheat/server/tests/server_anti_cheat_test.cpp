#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_anti_cheat_server(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::anti_cheat;

namespace {

core::ModuleRegistry& registry() {
    static core::ModuleRegistry made;
    static const bool registered = modules::register_anti_cheat_server(made).has_value();
    REQUIRE(registered);
    return made;
}

core::Result<std::unique_ptr<AntiCheatBackend>> try_make(std::string_view settings) {
    const core::Config config = core::Config::parse(settings).value();
    auto created = registry().create<AntiCheatBackend>(std::vector<std::string>{"server"}, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

std::unique_ptr<AntiCheatBackend> make(std::string_view settings = "") {
    auto made = try_make(settings);
    REQUIRE(made.has_value());
    return std::move(made.value());
}

Report invalid(PlayerId player) {
    return Report{.player = player, .kind = Kind::InvalidInput, .detail = "a throw from afar"};
}

} // namespace

TEST_CASE("The server anti-cheat warns, then kicks, the player reported") {
    auto backend = make();
    CHECK(backend->available());
    std::vector<Verdict> verdicts;
    for (int i = 0; i < 5; ++i) {
        backend->report(invalid(7), 0.0);
    }
    backend->poll(0.0, verdicts);
    REQUIRE(verdicts.size() == 1);
    CHECK(verdicts[0].player == 7);
    CHECK(verdicts[0].action == Verdict::Action::Warn);
    CHECK(verdicts[0].reason == "Warning: invalid actions");

    verdicts.clear();
    backend->poll(0.0, verdicts);
    CHECK(verdicts.empty());

    for (int i = 0; i < 5; ++i) {
        backend->report(invalid(7), 0.0);
    }
    backend->poll(0.0, verdicts);
    REQUIRE(verdicts.size() == 1);
    CHECK(verdicts[0].action == Verdict::Action::Kick);
    CHECK(verdicts[0].reason == "Disconnected: invalid actions");

    // Once kicked, nothing more about them until they are forgotten.
    verdicts.clear();
    backend->report(invalid(7), 0.0);
    backend->poll(0.0, verdicts);
    CHECK(verdicts.empty());
    CHECK(backend->stats().warnings == 1);
    CHECK(backend->stats().kicks == 1);
    CHECK(backend->stats().reports == 11);
}

TEST_CASE("The server anti-cheat forgives what is spread out, as a bad network causes") {
    auto backend = make();
    std::vector<Verdict> verdicts;
    // A refusal every 6 seconds, 100 of them, is forgiven each time.
    for (int i = 0; i < 100; ++i) {
        backend->report(invalid(3), i * 6.0);
        backend->poll(i * 6.0, verdicts);
    }
    CHECK(verdicts.empty());
    CHECK(backend->score(3).value() == doctest::Approx(10.0));
    CHECK_FALSE(backend->score(4).has_value());
}

TEST_CASE("The server anti-cheat counts kinds by their weights, and only logs desyncs") {
    auto backend = make("[anti_cheat.weights]\ntoo_many_inputs = 50\n");
    std::vector<Verdict> verdicts;
    for (int i = 0; i < 20; ++i) {
        backend->report(Report{.player = 1, .kind = Kind::Desync}, 0.0);
    }
    backend->report(Report{.player = 2, .kind = Kind::TooManyInputs}, 0.0);
    backend->report(Report{.player = 2, .kind = Kind::TooManyInputs}, 0.0);
    backend->poll(0.0, verdicts);
    REQUIRE(verdicts.size() == 1);
    CHECK(verdicts[0].player == 2);
    CHECK(verdicts[0].action == Verdict::Action::Kick);
    CHECK(verdicts[0].reason == "Disconnected: playing faster than the game");
    CHECK(backend->score(1).value() == 0.0);
}

TEST_CASE("The server anti-cheat warns again after the score falls, and forgets who left") {
    auto backend = make("[anti_cheat]\nwarn_at = 20\nkick_at = 1000\nforgive_per_second = 1\n");
    std::vector<Verdict> verdicts;
    backend->report(invalid(5), 0.0);
    backend->report(invalid(5), 0.0);
    backend->poll(0.0, verdicts);
    CHECK(verdicts.size() == 1);
    // Below half of warn_at, after 15 seconds: a warning again for the next.
    backend->poll(15.0, verdicts);
    backend->report(invalid(5), 15.0);
    backend->report(invalid(5), 15.0);
    backend->poll(15.0, verdicts);
    CHECK(verdicts.size() == 2);
    backend->forget(5);
    CHECK_FALSE(backend->score(5).has_value());
}

TEST_CASE("The server anti-cheat refuses settings out of range") {
    CHECK_FALSE(try_make("[anti_cheat]\nkick_at = 0\n").has_value());
    CHECK_FALSE(try_make("[anti_cheat]\nwarn_at = -1\n").has_value());
    CHECK_FALSE(try_make("[anti_cheat.weights]\nflying = 3\n").has_value());
    CHECK_FALSE(try_make("[anti_cheat.weights]\ninvalid_input = \"lots\"\n").has_value());
    CHECK(try_make("[anti_cheat.weights]\ninvalid_input = 0\n").has_value());
}

TEST_CASE("A kick carries the ban the settings ask for, and none by default") {
    for (const auto& [settings, minutes] :
         {std::pair{std::string_view(""), 0.0},
          std::pair{std::string_view("[anti_cheat]\nban_minutes = 10\n"), 10.0}}) {
        auto backend = make(settings);
        std::vector<Verdict> verdicts;
        for (int i = 0; i < 10; ++i) {
            backend->report(invalid(3), 0.0);
        }
        backend->poll(0.0, verdicts);
        REQUIRE(verdicts.size() == 1);
        CHECK(verdicts[0].action == Verdict::Action::Kick);
        CHECK(verdicts[0].ban_minutes == minutes);
    }
    CHECK_FALSE(try_make("[anti_cheat]\nban_minutes = -5\n").has_value());
    CHECK_FALSE(try_make("[anti_cheat]\nban_minutes = \"forever\"\n").has_value());
}
