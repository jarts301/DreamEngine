#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/interaction/interaction.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_interaction_nearest(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::interaction;
using core::Vec3;

core::Result<core::CreatedModule<Interaction>> create(const char* settings = "") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_interaction_nearest(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"nearest"};
    return registry.create<Interaction>(preference, config);
}

// The id chosen by a player at chest height who looks along -Z, or 0 for none.
std::uint64_t chosen(const Interaction& module, const std::vector<Candidate>& candidates,
                     std::optional<std::uint64_t> current = std::nullopt) {
    const Player player{.position = {0.0f, 1.2f, 0.0f}};
    const auto index = module.choose(player, candidates, current);
    return index.has_value() ? candidates[*index].id : 0;
}

} // namespace

TEST_CASE("Nearest interaction chooses what is near and in front") {
    const auto created = create();
    REQUIRE(created.has_value());
    const Interaction& module = *created.value().instance;

    CHECK(chosen(module, {}) == 0);
    CHECK(chosen(module, {{1, {0.0f, 1.2f, -1.4f}}, {2, {0.0f, 1.2f, -1.0f}}}) == 2);
    // Out of reach, and behind.
    CHECK(chosen(module, {{1, {0.0f, 1.2f, -1.6f}}, {2, {0.0f, 1.2f, 1.0f}}}) == 0);
    // As near, so the one looked at.
    CHECK(chosen(module, {{1, {0.6f, 1.2f, -0.8f}}, {2, {0.0f, 1.2f, -1.0f}}}) == 2);
    // One drawer above another.
    CHECK(chosen(module, {{1, {0.0f, 0.8f, -1.0f}}, {2, {0.0f, 1.2f, -1.0f}}}) == 2);
    // On the floor in front, and right under the player.
    CHECK(chosen(module, {{1, {0.0f, 0.0f, -0.7f}}}) == 1);
    CHECK(chosen(module, {{1, {0.0f, 0.0f, 0.2f}}}) == 1);
    CHECK(chosen(module, {{1, {0.0f, 1.2f, -1.4f}, 1.5f, 1}, {2, {0.0f, 1.2f, -0.5f}}}) == 1);
}

TEST_CASE("Nearest interaction stays with its choice between two alike") {
    const auto created = create();
    REQUIRE(created.has_value());
    const Interaction& module = *created.value().instance;
    const std::vector<Candidate> alike{{1, {-0.3f, 1.2f, -1.0f}}, {2, {0.32f, 1.2f, -1.0f}}};
    CHECK(chosen(module, alike) == 1);
    CHECK(chosen(module, alike, 2) == 2);
    // Not once the other is clearly better.
    CHECK(chosen(module, {{1, {0.0f, 1.2f, -0.6f}}, {2, {0.8f, 1.2f, -1.0f}}}, 2) == 1);
}

TEST_CASE("Nearest interaction reads its settings") {
    const auto narrow = create("[interaction.nearest]\nangle = 10\nkeep = 0");
    REQUIRE(narrow.has_value());
    CHECK(chosen(*narrow.value().instance, {{1, {0.5f, 1.2f, -1.0f}}}) == 0);
    CHECK_FALSE(create("[interaction.nearest]\nangle = 200").has_value());
    CHECK_FALSE(create("[interaction.nearest]\nkeep = \"no\"").has_value());
}
