#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "tests/collision_conformance.h"
#include "tests/feature_conformance.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_physics3d_jolt(core::ModuleRegistry& registry);
}

std::unique_ptr<dream::physics3d::PhysicsWorld> make_world() {
    using namespace dream;
    core::ModuleRegistry registry;
    REQUIRE(modules::register_physics3d_jolt(registry).has_value());

    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"jolt"};
    auto created = registry.create<physics3d::PhysicsWorld>(preference, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

TEST_CASE("Jolt worlds can coexist and be created again") {
    auto first = make_world();
    auto second = make_world();
    REQUIRE(first->create_body(conformance::floating_ball()).has_value());
    first.reset();
    second->step(conformance::k_step);
    second.reset();

    const auto third = make_world();
    CHECK(third->create_body(conformance::floating_ball()).has_value());
}

// Bodies made as they were before layers, meshes and characters came (ADR 0158) must still move as
// they did then, which these numbers were taken from.
TEST_CASE("Jolt bodies move as they did before characters came") {
    using namespace dream;
    using namespace dream::physics3d;
    const auto world = make_world();
    conformance::add_ground(*world);

    std::vector<BodyHandle> bodies;
    const auto add = [&](const Shape& shape, core::Vec3 position, core::Vec3 velocity, float mass,
                         float restitution) {
        bodies.push_back(world
                             ->create_body(BodyDesc{.shape = shape,
                                                    .position = position,
                                                    .linear_velocity = velocity,
                                                    .mass = mass,
                                                    .restitution = restitution})
                             .value());
    };
    add(BoxShape{}, {0.0f, 1.0f, 0.0f}, {}, 1.0f, 0.0f);
    add(BoxShape{}, {0.1f, 2.0f, 0.0f}, {}, 1.0f, 0.0f);
    add(SphereShape{0.4f}, {-4.0f, 1.5f, 0.1f}, {6.0f, 1.0f, 0.0f}, 3.0f, 0.4f);
    add(CapsuleShape{0.5f, 0.3f}, {3.0f, 2.0f, 1.0f}, {-1.0f, 0.0f, 0.5f}, 2.0f, 0.1f);
    add(BoxShape{core::Vec3{0.2f, 0.6f, 0.4f}}, {5.0f, 3.0f, 0.0f}, {}, 1.0f, 0.0f);
    const auto hinge = world->create_joint(
        JointDesc{bodies.back(), {}, HingeJoint{{5.0f, 3.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {}, {}}});
    REQUIRE(hinge.has_value());
    world->add_impulse(bodies.back(), {1.5f, 0.0f, 0.0f});

    // At one second, before small differences between processors can grow.
    conformance::run(*world, 60);
    const core::Vec3 before[] = {
        {0.879406035f, 0.999826610f, -0.000254043f}, {0.476315141f, 2.000755548f, 0.001256260f},
        {-0.020248890f, 0.942252040f, 0.100694440f}, {2.001134634f, 1.080364227f, 1.499432683f},
        {4.922432899f, 3.004585505f, 0.0f},
    };
    // Exactly the same on the PC the numbers are from; other processors round otherwise.
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        CAPTURE(i);
        CHECK(core::length(world->body_state(bodies[i])->position - before[i]) < 0.005f);
    }
}
