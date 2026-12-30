#pragma once

// Tests for backends with all of physics3d::Features: level shapes, layers, shape casts and
// characters (ADR 0158). Include after collision_conformance.h.

#include "tests/collision_conformance.h"

#include <memory>
#include <vector>

namespace conformance {

using core::Vec3;

inline BodyHandle add_box(PhysicsWorld& world, Vec3 center, Vec3 half_extents,
                          MotionType motion = MotionType::Static, core::Quat rotation = {},
                          std::uint64_t user_data = 0) {
    return world
        .create_body(BodyDesc{.shape = BoxShape{half_extents},
                              .motion = motion,
                              .position = center,
                              .rotation = rotation,
                              .user_data = user_data})
        .value();
}

// A flat square of 2 * `cells` by 2 * `cells` triangles of a meter a side, with its top at y = 0.
inline MeshShape flat_mesh(int cells) {
    auto mesh = std::make_shared<TriangleMesh>();
    const int side = 2 * cells + 1;
    for (int z = 0; z < side; ++z) {
        for (int x = 0; x < side; ++x) {
            mesh->vertices.push_back(
                Vec3{static_cast<float>(x - cells), 0.0f, static_cast<float>(z - cells)});
        }
    }
    for (int z = 0; z + 1 < side; ++z) {
        for (int x = 0; x + 1 < side; ++x) {
            const auto at = [&](int dx, int dz) {
                return static_cast<std::uint32_t>((z + dz) * side + x + dx);
            };
            for (const std::uint32_t index :
                 {at(0, 0), at(0, 1), at(1, 0), at(1, 0), at(0, 1), at(1, 1)}) {
                mesh->indices.push_back(index);
            }
        }
    }
    return MeshShape{std::move(mesh)};
}

// Steps as one mesh, going up along +X from x = 0: each `rise` high and `run` deep, 4 m wide.
inline MeshShape stairs_mesh(int steps, float rise, float run) {
    auto mesh = std::make_shared<TriangleMesh>();
    const auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
        const auto first = static_cast<std::uint32_t>(mesh->vertices.size());
        for (const Vec3 corner : {a, b, c, d}) {
            mesh->vertices.push_back(corner);
        }
        for (const std::uint32_t index : {0u, 1u, 2u, 0u, 2u, 3u}) {
            mesh->indices.push_back(first + index);
        }
    };
    for (int i = 0; i < steps; ++i) {
        const float x = static_cast<float>(i) * run;
        const float y = static_cast<float>(i) * rise;
        const float deep = i + 1 == steps ? 5.0f : run;
        quad({x, y, -2.0f}, {x, y, 2.0f}, {x, y + rise, 2.0f}, {x, y + rise, -2.0f});
        quad({x, y + rise, -2.0f}, {x, y + rise, 2.0f}, {x + deep, y + rise, 2.0f},
             {x + deep, y + rise, -2.0f});
    }
    return MeshShape{std::move(mesh)};
}

// Drives a character the simplest way there is: its walk, plus gravity in the air.
struct Walker {
    PhysicsWorld& world;
    CharacterHandle handle;
    float falling = 0.0f;

    Walker(PhysicsWorld& in, CharacterDesc desc) : world(in) {
        handle = world.create_character(desc).value();
    }

    [[nodiscard]] CharacterState state() const {
        return world.character_state(handle).value();
    }

    void walk(Vec3 velocity, int steps, float jump = 0.0f) {
        for (int i = 0; i < steps; ++i) {
            const CharacterState now = state();
            const bool stands = now.ground == CharacterState::Ground::Standing;
            falling = stands ? now.ground_velocity.y : falling - 9.81f * k_step;
            if (stands && i == 0) {
                falling += jump;
            }
            Vec3 moved = velocity + Vec3{0.0f, falling, 0.0f};
            if (stands) {
                moved.x += now.ground_velocity.x;
                moved.z += now.ground_velocity.z;
            }
            world.move_character(handle, moved, k_step);
            world.step(k_step);
        }
    }
};

inline int count_contacts(const PhysicsWorld& world, ContactEvent::Kind kind, std::uint64_t a,
                          std::uint64_t b) {
    int count = 0;
    for (const ContactEvent& event : world.contact_events()) {
        if (event.kind == kind && ((event.user_data_a == a && event.user_data_b == b) ||
                                   (event.user_data_a == b && event.user_data_b == a))) {
            ++count;
        }
    }
    return count;
}

} // namespace conformance

TEST_CASE("Physics3D rejects level shapes and characters that make no sense") {
    using namespace conformance;
    const auto world = make_world();
    REQUIRE(world->features().level_shapes);
    REQUIRE(world->features().characters);

    BodyDesc desc{.shape = MeshShape{}, .motion = MotionType::Static};
    CHECK_FALSE(world->create_body(desc).has_value());
    desc.shape = flat_mesh(1);
    CHECK(world->create_body(desc).has_value());
    desc.motion = MotionType::Dynamic;
    CHECK_FALSE(world->create_body(desc).has_value());

    // An index past the last vertex, and triangles without an area.
    auto broken = std::make_shared<TriangleMesh>();
    broken->vertices = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    broken->indices = {0, 1, 3};
    desc = BodyDesc{.shape = MeshShape{broken}, .motion = MotionType::Static};
    CHECK_FALSE(world->create_body(desc).has_value());
    broken->indices = {0, 1, 1};
    CHECK_FALSE(world->create_body(desc).has_value());

    // Three points, and four in one plane.
    const auto points = std::make_shared<std::vector<Vec3>>(
        std::vector<Vec3>{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}});
    CHECK_FALSE(world->create_body(BodyDesc{.shape = ConvexShape{points}}).has_value());

    CharacterDesc character;
    character.shape.radius = 0.0f;
    CHECK_FALSE(world->create_character(character).has_value());
    character = CharacterDesc{};
    character.max_slope_radians = 2.0f;
    CHECK_FALSE(world->create_character(character).has_value());
}

TEST_CASE("Physics3D a ball rolls over a mesh as one contact") {
    using namespace conformance;
    const auto world = make_world();
    REQUIRE(world
                ->create_body(
                    BodyDesc{.shape = flat_mesh(8), .motion = MotionType::Static, .user_data = 1})
                .has_value());
    const BodyHandle ball = world
                                ->create_body(BodyDesc{.shape = SphereShape{0.5f},
                                                       .position = {-5.0f, 0.6f, 0.3f},
                                                       .linear_velocity = {4.0f, 0.0f, 0.0f},
                                                       .user_data = 2})
                                .value();
    int began = 0;
    int ended = 0;
    for (int i = 0; i < 90; ++i) {
        world->step(k_step);
        began += count_contacts(*world, ContactEvent::Kind::Began, 1, 2);
        ended += count_contacts(*world, ContactEvent::Kind::Ended, 1, 2);
    }
    const BodyState rolled = world->body_state(ball).value();
    CHECK(rolled.position.x > -2.0f);
    // The seams between triangles neither lift it nor turn it aside.
    CHECK(rolled.position.y == doctest::Approx(0.5f).epsilon(0.05));
    CHECK(rolled.position.z == doctest::Approx(0.3f).epsilon(0.05));
    CHECK(began == 1);
    CHECK(ended == 0);

    world->set_transform(ball, {0.0f, 10.0f, 0.0f}, core::Quat{});
    for (int i = 0; i < 3; ++i) {
        world->step(k_step);
        ended += count_contacts(*world, ContactEvent::Kind::Ended, 1, 2);
    }
    CHECK(ended == 1);
}

TEST_CASE("Physics3D a convex shape rests on its flat side") {
    using namespace conformance;
    const auto world = make_world();
    add_ground(*world);
    // A wedge, 1 m wide and high.
    const auto points = std::make_shared<std::vector<Vec3>>(std::vector<Vec3>{
        {-0.5f, 0.0f, -0.5f},
        {0.5f, 0.0f, -0.5f},
        {-0.5f, 0.0f, 0.5f},
        {0.5f, 0.0f, 0.5f},
        {-0.5f, 1.0f, -0.5f},
        {-0.5f, 1.0f, 0.5f},
    });
    const BodyHandle wedge =
        world->create_body(BodyDesc{.shape = ConvexShape{points}, .position = {0.0f, 1.0f, 0.0f}})
            .value();
    run(*world, 120);
    // Its position is the points' origin, not its center of mass.
    CHECK(world->body_state(wedge)->position.y == doctest::Approx(0.5f).epsilon(0.05));
}

TEST_CASE("Physics3D bodies collide only with the layers they should") {
    using namespace conformance;
    const auto world = make_world();
    add_ground(*world);
    constexpr std::uint32_t k_ghosts = 2;
    BodyDesc desc = floating_ball({0.0f, 2.0f, 0.0f});
    desc.layers = k_ghosts;
    desc.collides_with = k_ghosts;
    const BodyHandle ghost = world->create_body(desc).value();
    // One side saying no is enough.
    desc = floating_ball({5.0f, 2.0f, 0.0f});
    desc.collides_with = k_all_layers & ~k_default_layer;
    const BodyHandle other = world->create_body(desc).value();
    desc = floating_ball({-5.0f, 2.0f, 0.0f});
    desc.layers = k_ghosts;
    const BodyHandle solid = world->create_body(desc).value();

    // Queries choose by layer, and can leave one body out.
    const Vec3 above{0.0f, 5.0f, 0.0f};
    const Vec3 down{0.0f, -1.0f, 0.0f};
    CHECK(world->cast_ray(above, down, 20.0f)->body == ghost);
    CHECK(world->cast_ray_filtered(above, down, 20.0f, {})->body == ghost);
    CHECK(world->cast_ray_filtered(above, down, 20.0f, {.layers = k_default_layer})->user_data ==
          1);
    CHECK(world->cast_ray_filtered(above, down, 20.0f, {.ignore = ghost})->user_data == 1);
    CHECK_FALSE(
        world->cast_ray_filtered(above, down, 20.0f, {.layers = k_ghosts, .ignore = ghost}));

    run(*world, 120);
    CHECK(world->body_state(ghost)->position.y < 0.0f);
    CHECK(world->body_state(other)->position.y < 0.0f);
    CHECK(world->body_state(solid)->position.y > 0.9f);
}

TEST_CASE("Physics3D casts a shape to the first body it meets") {
    using namespace conformance;
    const auto world = make_world();
    const BodyHandle wall = add_box(*world, {5.0f, 0.0f, 0.0f}, {0.5f, 2.0f, 2.0f});
    BodyDesc sensor{
        .shape = BoxShape{}, .motion = MotionType::Static, .position = {2.0f, 0.0f, 0.0f}};
    sensor.is_sensor = true;
    REQUIRE(world->create_body(sensor).has_value());

    const SphereShape ball{0.25f};
    const Vec3 along{2.0f, 0.0f, 0.0f}; // Any length will do.
    const auto hit = world->cast_shape(ball, {}, {}, along, 10.0f, {});
    REQUIRE(hit.has_value());
    CHECK(hit->body == wall);
    CHECK(hit->distance == doctest::Approx(4.25f).epsilon(0.01));
    CHECK(hit->point.x == doctest::Approx(4.5f).epsilon(0.01));
    CHECK(hit->normal.x == doctest::Approx(-1.0f).epsilon(0.01));

    CHECK_FALSE(world->cast_shape(ball, {}, {}, along, 4.0f, {}).has_value());
    CHECK_FALSE(world->cast_shape(ball, {}, {}, along, 10.0f, {.ignore = wall}).has_value());
    // It passes beside what a ray through its middle would miss too, but not by less than its size.
    CHECK(world->cast_shape(ball, {0.0f, 2.2f, 0.0f}, {}, along, 10.0f, {}).has_value());
    CHECK_FALSE(world->cast_shape(ball, {0.0f, 2.3f, 0.0f}, {}, along, 10.0f, {}).has_value());

    const auto inside = world->cast_shape(ball, {4.4f, 0.0f, 0.0f}, {}, along, 10.0f, {});
    REQUIRE(inside.has_value());
    CHECK(inside->distance == 0.0f);
}

TEST_CASE("Physics3D a character stands, walks and falls") {
    using namespace conformance;
    const auto world = make_world();
    add_box(*world, {0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    Walker walker(*world, CharacterDesc{.position = {0.0f, 1.0f, 0.0f}});
    CHECK(walker.state().ground == CharacterState::Ground::InAir);

    walker.walk({}, 60);
    CHECK(walker.state().ground == CharacterState::Ground::Standing);
    CHECK(std::abs(walker.state().position.y) < 0.03f);

    walker.walk({3.0f, 0.0f, 0.0f}, 60);
    CHECK(walker.state().position.x == doctest::Approx(3.0f).epsilon(0.02));
    CHECK(walker.state().velocity.x == doctest::Approx(3.0f).epsilon(0.02));

    // A jump leaves the ground, and lands.
    walker.walk({}, 15, 4.0f);
    CHECK(walker.state().ground == CharacterState::Ground::InAir);
    CHECK(walker.state().position.y > 0.5f);
    walker.walk({}, 60);
    CHECK(walker.state().ground == CharacterState::Ground::Standing);

    walker.walk({3.0f, 0.0f, 0.0f}, 90);
    CHECK(walker.state().ground == CharacterState::Ground::InAir);
    CHECK(walker.state().position.y < -0.5f);

    world->set_character_position(walker.handle, {});
    CHECK(walker.state().ground == CharacterState::Ground::Standing);
    world->destroy_character(walker.handle);
    CHECK_FALSE(world->character_state(walker.handle).has_value());
    CHECK(world->body_count() == 1);
}

TEST_CASE("Physics3D a character climbs steps of boxes and of triangles, and comes down them") {
    using namespace conformance;
    for (const bool triangles : {false, true}) {
        CAPTURE(triangles);
        const auto world = make_world();
        add_box(*world, {0.0f, -0.5f, 0.0f}, {20.0f, 0.5f, 5.0f});
        constexpr int k_steps = 8;
        if (triangles) {
            REQUIRE(world
                        ->create_body(BodyDesc{.shape = stairs_mesh(k_steps, 0.25f, 0.3f),
                                               .motion = MotionType::Static,
                                               .position = {2.0f, 0.0f, 0.0f}})
                        .has_value());
        } else {
            for (int i = 0; i < k_steps; ++i) {
                const float height = 0.25f * static_cast<float>(i + 1);
                const float from = 2.0f + 0.3f * static_cast<float>(i);
                add_box(*world, {0.5f * (from + 10.0f), 0.5f * height, 0.0f},
                        {0.5f * (10.0f - from), 0.5f * height, 2.0f});
            }
        }
        // Slow, fast, and at an angle.
        for (const Vec3 speed :
             {Vec3{1.5f, 0.0f, 0.0f}, Vec3{6.0f, 0.0f, 0.0f}, Vec3{2.0f, 0.0f, 0.4f}}) {
            CAPTURE(speed.x);
            Walker walker(*world, CharacterDesc{.position = {0.0f, 0.02f, -0.5f}});
            const int needed = static_cast<int>(5.5f / speed.x / k_step);
            walker.walk(speed, needed);
            // Hardly slower than on the flat, where it would have gone 5.5 m.
            CHECK(walker.state().position.x > 5.2f);
            CHECK(walker.state().position.y == doctest::Approx(2.0f).epsilon(0.03));

            // Never leaves the ground on the way down at a walk.
            int in_air = 0;
            for (int i = 0; i < 240; ++i) {
                walker.walk({-1.5f, 0.0f, 0.0f}, 1);
                in_air += walker.state().ground == CharacterState::Ground::InAir ? 1 : 0;
            }
            CHECK(in_air == 0);
            CHECK(std::abs(walker.state().position.y) < 0.05f);
            world->destroy_character(walker.handle);
        }
    }
}

TEST_CASE("Physics3D a character is stopped by high steps, steep slopes and walls") {
    using namespace conformance;
    const auto world = make_world();
    add_box(*world, {0.0f, -0.5f, 0.0f}, {30.0f, 0.5f, 30.0f});
    const auto slope = [&](float degrees, float z) {
        const float angle = core::radians(degrees);
        const core::Quat rotation = core::quat_from_axis_angle({0.0f, 0.0f, 1.0f}, angle);
        // Its top goes through (2, 0).
        const Vec3 center = Vec3{2.0f, 0.0f, z} + core::rotate(rotation, Vec3{4.0f, -0.5f, 0.0f});
        add_box(*world, center, {4.0f, 0.5f, 1.5f}, MotionType::Static, rotation);
    };
    slope(35.0f, 0.0f);
    slope(65.0f, 5.0f);
    add_box(*world, {5.0f, 0.3f, 10.0f}, {3.0f, 0.3f, 1.5f}); // A step of 60 cm.
    add_box(*world, {5.0f, 2.0f, -5.0f}, {3.0f, 2.0f, 1.5f}); // A wall.

    const Vec3 ahead{3.0f, 0.0f, 0.0f};
    Walker on_slope(*world, CharacterDesc{.position = {0.0f, 0.02f, 0.0f}});
    on_slope.walk(ahead, 120);
    CHECK(on_slope.state().position.y > 1.5f);
    // It doesn't creep down while it stands.
    const Vec3 stood = on_slope.state().position;
    on_slope.walk({}, 120);
    CHECK(core::length(on_slope.state().position - stood) < 0.02f);

    for (const float z : {5.0f, 10.0f, -5.0f}) {
        CAPTURE(z);
        Walker walker(*world, CharacterDesc{.position = {0.0f, 0.02f, z}});
        walker.walk(ahead, 120);
        CHECK(walker.state().position.x < 2.5f);
        CHECK(walker.state().position.y < 0.35f);
        world->destroy_character(walker.handle);
    }

    // It slides along a wall it walks into at an angle, and past the wall's corner.
    Walker slides(*world, CharacterDesc{.position = {1.0f, 0.02f, -6.0f}});
    slides.walk({2.0f, 0.0f, 2.0f}, 180);
    CHECK(slides.state().position.z > -3.5f);
    CHECK(slides.state().position.x > 2.5f);
}

TEST_CASE("Physics3D a character walks out of every corner of a room") {
    using namespace conformance;
    const auto world = make_world();
    add_box(*world, {0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f});
    add_box(*world, {3.5f, 1.5f, 0.0f}, {0.5f, 1.5f, 4.0f});
    add_box(*world, {-3.5f, 1.5f, 0.0f}, {0.5f, 1.5f, 4.0f});
    add_box(*world, {0.0f, 1.5f, 3.5f}, {4.0f, 1.5f, 0.5f});
    add_box(*world, {0.0f, 1.5f, -3.5f}, {4.0f, 1.5f, 0.5f});
    Walker walker(*world, CharacterDesc{.position = {0.0f, 0.02f, 0.0f}});
    for (const Vec3 corner : {Vec3{1.0f, 0.0f, 1.0f}, Vec3{-1.0f, 0.0f, 1.0f},
                              Vec3{-1.0f, 0.0f, -1.0f}, Vec3{1.0f, 0.0f, -1.0f}}) {
        CAPTURE(corner.x);
        CAPTURE(corner.z);
        walker.walk(corner * 3.0f, 180);
        const Vec3 pushed = walker.state().position;
        CHECK(std::abs(pushed.x) < 2.75f);
        CHECK(std::abs(pushed.z) < 2.75f);
        CHECK(core::length(pushed) > 3.0f);
        // Half a second at 4.2 m/s, back out.
        walker.walk(corner * -3.0f, 30);
        CHECK(core::length(walker.state().position - pushed) > 2.0f);
    }
}

TEST_CASE("Physics3D a character rides a lift, pushes boxes and is found by the rest") {
    using namespace conformance;
    const auto world = make_world();
    add_box(*world, {0.0f, -0.5f, 0.0f}, {20.0f, 0.5f, 20.0f});

    const BodyHandle lift =
        add_box(*world, {-5.0f, -0.4f, 0.0f}, {1.0f, 0.5f, 1.0f}, MotionType::Kinematic);
    Walker rider(*world, CharacterDesc{.position = {-5.0f, 0.12f, 0.0f}, .user_data = 7});
    for (int i = 1; i <= 60; ++i) {
        const float moved = static_cast<float>(i) / 60.0f;
        world->move_kinematic(lift, {-5.0f + moved, -0.4f + 2.0f * moved, 0.0f}, {}, k_step);
        rider.walk({}, 1);
    }
    CHECK(rider.state().ground == CharacterState::Ground::Standing);
    CHECK(rider.state().position.y == doctest::Approx(2.1f).epsilon(0.03));
    CHECK(rider.state().position.x == doctest::Approx(-4.0f).epsilon(0.03));

    const BodyHandle crate =
        add_box(*world, {2.0f, 0.4f, 0.0f}, {0.4f, 0.4f, 0.4f}, MotionType::Dynamic);
    BodyDesc zone{.shape = BoxShape{{0.5f, 1.0f, 1.0f}},
                  .motion = MotionType::Static,
                  .position = {1.0f, 1.0f, 0.0f},
                  .is_sensor = true,
                  .user_data = 9};
    REQUIRE(world->create_body(zone).has_value());
    Walker pusher(*world, CharacterDesc{.position = {0.0f, 0.02f, 0.0f}, .user_data = 8});
    int entered = 0;
    for (int i = 0; i < 120; ++i) {
        pusher.walk({2.0f, 0.0f, 0.0f}, 1);
        entered += count_contacts(*world, ContactEvent::Kind::Began, 8, 9);
    }
    CHECK(entered == 1);
    CHECK(world->body_state(crate)->position.x > 2.3f);

    // Rays find it, and leave it out when told to.
    const Vec3 at = pusher.state().position + Vec3{0.0f, 0.9f, 0.0f};
    const auto found = world->cast_ray(at + Vec3{0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, -1.0f}, 10.0f);
    REQUIRE(found.has_value());
    CHECK(found->user_data == 8);
    CHECK(found->body == pusher.state().body);
    CHECK_FALSE(world
                    ->cast_ray_filtered(at + Vec3{0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, -1.0f}, 10.0f,
                                        {.ignore = pusher.state().body})
                    .has_value());

    // Its body is its own: what changes bodies leaves it alone.
    world->destroy_body(pusher.state().body);
    world->set_transform(pusher.state().body, {}, {});
    world->step(k_step);
    CHECK(world->cast_ray(at + Vec3{0.0f, 0.0f, 3.0f}, {0.0f, 0.0f, -1.0f}, 10.0f).has_value());

    // Characters block each other.
    Walker other(*world,
                 CharacterDesc{.position = pusher.state().position + Vec3{0.0f, 0.0f, -2.0f}});
    other.walk({0.0f, 0.0f, 2.0f}, 90);
    CHECK(other.state().position.z < pusher.state().position.z - 0.55f);
}

TEST_CASE("Physics3D a character crouches, and stands up only where it fits") {
    using namespace conformance;
    const auto world = make_world();
    add_box(*world, {0.0f, -0.5f, 0.0f}, {10.0f, 0.5f, 10.0f});
    add_box(*world, {3.0f, 1.8f, 0.0f}, {1.0f, 0.5f, 2.0f}); // A beam 1.3 m up.
    const CapsuleShape standing{.half_height = 0.6f, .radius = 0.3f};
    const CapsuleShape crouched{.half_height = 0.25f, .radius = 0.3f};
    Walker walker(*world, CharacterDesc{.shape = standing, .position = {0.0f, 0.02f, 0.0f}});

    walker.walk({2.0f, 0.0f, 0.0f}, 90);
    CHECK(walker.state().position.x < 1.8f);
    CHECK(world->set_character_shape(walker.handle, crouched));
    walker.walk({2.0f, 0.0f, 0.0f}, 45);
    CHECK(walker.state().position.x > 2.5f);
    CHECK_FALSE(world->set_character_shape(walker.handle, standing));
    walker.walk({2.0f, 0.0f, 0.0f}, 60);
    CHECK(world->set_character_shape(walker.handle, standing));
    CHECK(std::abs(walker.state().position.y) < 0.03f);
}

TEST_CASE("Physics3D a character passes through the layers it doesn't collide with") {
    using namespace conformance;
    const auto world = make_world();
    add_box(*world, {0.0f, -0.5f, 0.0f}, {10.0f, 0.5f, 10.0f});
    constexpr std::uint32_t k_debris = 4;
    REQUIRE(world
                ->create_body(BodyDesc{.shape = BoxShape{{0.5f, 2.0f, 2.0f}},
                                       .motion = MotionType::Static,
                                       .position = {2.0f, 2.0f, 0.0f},
                                       .layers = k_debris})
                .has_value());
    Walker walker(*world, CharacterDesc{.position = {0.0f, 0.02f, 0.0f},
                                        .collides_with = k_all_layers & ~k_debris});
    walker.walk({3.0f, 0.0f, 0.0f}, 90);
    CHECK(walker.state().position.x > 4.0f);
}

TEST_CASE("Physics3D a swing-twist joint bends as far as its limits") {
    using namespace conformance;
    const auto world = make_world();
    REQUIRE(world->features().swing_twist);
    // Two rods in a row along +X from the origin, which their joint is at. The first is held.
    const auto rod = [&](float x, MotionType motion) {
        return world
            ->create_body(BodyDesc{.shape = BoxShape{{0.4f, 0.05f, 0.05f}},
                                   .motion = motion,
                                   .position = {x, 5.0f, 0.0f}})
            .value();
    };
    const auto angle_after = [&](const SwingTwistJoint& type, core::Vec3 spin) {
        const BodyHandle held = rod(-0.5f, MotionType::Static);
        const BodyHandle loose = rod(0.5f, MotionType::Dynamic);
        const auto joint =
            world->create_joint(JointDesc{.body_a = loose, .body_b = held, .type = type});
        REQUIRE(joint.has_value());
        world->set_angular_velocity(loose, spin);
        for (int i = 0; i < 240; ++i) {
            world->step(k_step);
        }
        const core::Quat rotation = world->body_state(loose)->rotation;
        world->destroy_body(loose);
        world->destroy_body(held);
        return rotation;
    };
    const auto droop = [](core::Quat rotation) {
        return std::asin(-core::rotate(rotation, Vec3{1.0f, 0.0f, 0.0f}).y);
    };

    // It hangs down by its own weight as far as it swings.
    SwingTwistJoint ball{.anchor = {0.0f, 5.0f, 0.0f}, .swing_radians = 0.5f};
    CHECK(droop(angle_after(ball, {})) == doctest::Approx(0.5f).epsilon(0.1));

    // As a hinge about the axis across it, whose frames have their X along Z. Turned a little
    // already as it is made, it still ends where its limit is from the middle.
    const core::Quat across = core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -core::k_pi / 2.0f);
    SwingTwistJoint hinge{.anchor = {0.0f, 5.0f, 0.0f},
                          .frame_a = across,
                          .frame_b = across,
                          .swing_radians = 0.0f,
                          .min_twist_radians = -0.8f,
                          .max_twist_radians = 0.0f};
    CHECK(droop(angle_after(hinge, {})) == doctest::Approx(0.8f).epsilon(0.1));
    hinge.frame_a = core::quat_from_axis_angle({0.0f, 0.0f, 1.0f}, -0.3f) * across;
    CHECK(droop(angle_after(hinge, {})) == doctest::Approx(0.5f).epsilon(0.1));

    ball.swing_radians = -1.0f;
    const BodyHandle one = rod(0.5f, MotionType::Dynamic);
    CHECK_FALSE(world->create_joint(JointDesc{.body_a = one, .type = ball}).has_value());
}
