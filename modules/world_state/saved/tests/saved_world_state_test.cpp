#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/world_state/world_state.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_world_state_saved(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::world_state;

std::unique_ptr<WorldState> create() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_world_state_saved(registry).has_value());
    const std::vector<std::string> preference{"saved"};
    auto created = registry.create<WorldState>(preference, core::Config::parse("").value());
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

} // namespace

TEST_CASE("Saved world state keeps values by name") {
    const auto state = create();
    CHECK_FALSE(state->get("door").has_value());
    state->set("door", true);
    state->set("door", std::int64_t{3});
    CHECK((state->get("door") == Value{std::int64_t{3}}));
    state->erase("door");
    state->erase("door");
    CHECK_FALSE(state->get("door").has_value());
    state->set("door", false);
    state->clear();
    CHECK_FALSE(state->get("door").has_value());
}

TEST_CASE("Saved world state comes back from its text exactly") {
    const std::vector<std::pair<std::string, Value>> values{
        {"no", false},
        {"yes", true},
        {"least", std::numeric_limits<std::int64_t>::min()},
        {"most", std::numeric_limits<std::int64_t>::max()},
        {"tenth", 0.1},
        {"minus nothing", -0.0},
        {"endless", std::numeric_limits<double>::infinity()},
        {"list", std::vector<double>{1.0, -2.5, 1e-300}},
        {"empty list", std::vector<double>{}},
        {"text", std::string("two\nlines\tand \\n, \r")},
        {"no text", std::string()},
        {"a\tkey\nwith\\everything", true},
        {"", true},
    };
    const auto state = create();
    for (const auto& [key, value] : values) {
        state->set(key, value);
    }
    const std::string text = state->write();

    const auto other = create();
    other->set("from before", true);
    REQUIRE(other->read(text).has_value());
    CHECK_FALSE(other->get("from before").has_value());
    for (const auto& [key, value] : values) {
        CAPTURE(key);
        CHECK((other->get(key) == value));
    }
    CHECK(other->write() == text);

    REQUIRE(other->read(create()->write()).has_value());
    CHECK_FALSE(other->get("yes").has_value());
}

TEST_CASE("Saved world state refuses damaged text and keeps what it had") {
    const auto state = create();
    state->set("door", true);
    const std::string good = state->write();
    for (const std::string& bad :
         {std::string(), std::string("world_state 2\n"), good.substr(0, good.size() - 1),
          good + "key\n", good + "key\tb\n", good + "key\tb\t2\n", good + "key\ti\t\n",
          good + "key\ti\t12x\n", good + "key\ti\t99999999999999999999\n", good + "key\td\tz\n",
          good + "key\tl\t1  2\n", good + "key\ts\tend\\\n", good + "key\ts\t\\x\n",
          good + "key\tq\t1\n", good + "k\\\ti\t1\n"}) {
        CAPTURE(bad);
        CHECK_FALSE(state->read(bad).has_value());
        CHECK(state->write() == good);
    }
}
