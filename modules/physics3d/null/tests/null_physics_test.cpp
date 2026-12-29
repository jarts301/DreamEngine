#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "tests/conformance.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_physics3d_null(core::ModuleRegistry& registry);
}

std::unique_ptr<dream::physics3d::PhysicsWorld> make_world() {
    using namespace dream;
    core::ModuleRegistry registry;
    REQUIRE(modules::register_physics3d_null(registry).has_value());

    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"null"};
    auto created = registry.create<physics3d::PhysicsWorld>(preference, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

TEST_CASE("Null characters go where they are told, always as if they stood") {
    using namespace dream;
    using namespace dream::physics3d;
    const auto world = make_world();
    CHECK(world->features().characters);
    const CharacterHandle character =
        world->create_character(CharacterDesc{.position = {1.0f, 2.0f, 3.0f}}).value();
    world->move_character(character, {2.0f, 0.0f, 0.0f}, 0.5f);
    const CharacterState state = world->character_state(character).value();
    CHECK(state.position.x == doctest::Approx(2.0f));
    CHECK(state.ground == CharacterState::Ground::Standing);

    // Its body is where it is, and only it moves or destroys that.
    CHECK(world->body_state(state.body)->position.x == doctest::Approx(2.0f));
    world->set_transform(state.body, {}, {});
    world->destroy_body(state.body);
    CHECK(world->body_state(state.body)->position.x == doctest::Approx(2.0f));
    CHECK(world->body_count() == 1);
    world->destroy_character(character);
    CHECK(world->body_count() == 0);
    CHECK_FALSE(world->character_state(character).has_value());
}
