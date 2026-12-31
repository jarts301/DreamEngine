#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/module_registry.h"
#include "dream/particles/particles.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_particles_cpu(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::particles;
using doctest::Approx;

namespace {

std::unique_ptr<ParticleSystem> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_particles_cpu(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"cpu"};
    auto created = registry.create<ParticleSystem>(preference, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

EmitterHandle emitter(ParticleSystem& system, const EmitterDesc& desc) {
    const core::Result<EmitterHandle> made = system.create_emitter(desc);
    REQUIRE(made.has_value());
    return made.value();
}

const core::Mat4 k_identity = core::translation(core::Vec3{});

} // namespace

TEST_CASE("Particles are born at the emitter's rate") {
    auto system = make();
    const EmitterHandle handle = emitter(*system, EmitterDesc{.rate = 10.0f,
                                                              .lifetime = {5.0f, 5.0f}});
    for (int step = 0; step < 10; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    CHECK(system->particles(handle).size() == 10);
}

TEST_CASE("Particles die at the end of their lifetime") {
    auto system = make();
    const EmitterHandle handle = emitter(
        *system, EmitterDesc{.rate = 0.0f, .burst = 5, .lifetime = {0.5f, 0.5f}});
    system->update(handle, k_identity, 0.1f, true);
    CHECK(system->particles(handle).size() == 5);
    for (int step = 0; step < 5; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    CHECK(system->particles(handle).empty());
}

TEST_CASE("No more than max_particles are alive") {
    auto system = make();
    const EmitterHandle handle = emitter(
        *system, EmitterDesc{.rate = 1000.0f, .max_particles = 50, .lifetime = {10.0f, 10.0f}});
    system->update(handle, k_identity, 0.2f, true);
    CHECK(system->particles(handle).size() == 50);
}

TEST_CASE("An enormous rate fills the emitter, and nothing worse") {
    auto system = make();
    const EmitterHandle handle =
        emitter(*system, EmitterDesc{.rate = 1.0e30f, .max_particles = 100});
    for (int frame = 0; frame < 3; ++frame) {
        system->update(handle, k_identity, 0.1f, true);
        CHECK(system->particles(handle).size() == 100);
    }
}

TEST_CASE("Gravity and speed move particles, and color and size change over their life") {
    auto system = make();
    const EmitterHandle handle = emitter(
        *system, EmitterDesc{.rate = 0.0f,
                             .burst = 1,
                             .shape = EmitterShape::Cone,
                             .cone_angle = 0.0f,
                             .lifetime = {2.0f, 2.0f},
                             .speed = {2.0f, 2.0f},
                             .size = {1.0f, 1.0f},
                             .end_size = 3.0f,
                             .start_color = {1.0f, 0.0f, 0.0f, 1.0f},
                             .end_color = {0.0f, 0.0f, 1.0f, 0.0f},
                             .gravity = {1.0f, 0.0f, 0.0f}});
    // Born at the origin, going up at 2 m/s, then pushed along +X.
    system->update(handle, core::translation(core::Vec3{0.0f, 0.0f, 5.0f}), 0.0f, true);
    for (int step = 0; step < 10; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    REQUIRE(system->particles(handle).size() == 1);
    const Particle& particle = system->particles(handle)[0];
    // Halfway through its life: twice as big, colors half mixed.
    CHECK(particle.size == Approx(2.0f));
    CHECK(particle.color.x == Approx(0.5f));
    CHECK(particle.color.z == Approx(0.5f));
    CHECK(particle.color.w == Approx(0.5f));
    // It stays where it was born in the world, at z = 5, after the emitter moved.
    CHECK(particle.position.z == Approx(5.0f));
    CHECK(particle.position.y == Approx(2.0f).epsilon(0.01));
    CHECK(particle.position.x > 0.3f);
}

TEST_CASE("Local-space particles follow their emitter") {
    auto system = make();
    const EmitterHandle handle = emitter(*system, EmitterDesc{.rate = 0.0f,
                                                              .burst = 1,
                                                              .speed = {0.0f, 0.0f},
                                                              .local_space = true});
    system->update(handle, k_identity, 0.0f, true);
    system->update(handle, core::translation(core::Vec3{3.0f, 0.0f, 0.0f}), 0.1f, true);
    REQUIRE(system->particles(handle).size() == 1);
    CHECK(system->particles(handle)[0].position.x == Approx(3.0f));
}

TEST_CASE("A one-off burst finishes once its particles have died") {
    auto system = make();
    const EmitterHandle handle = emitter(*system, EmitterDesc{.rate = 100.0f,
                                                              .burst = 8,
                                                              .loop = false,
                                                              .lifetime = {0.3f, 0.3f}});
    system->update(handle, k_identity, 0.1f, true);
    // Only the burst: the rate doesn't apply to a one-off.
    CHECK(system->particles(handle).size() == 8);
    CHECK_FALSE(system->finished(handle));
    for (int step = 0; step < 4; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    CHECK(system->finished(handle));

    system->restart(handle);
    CHECK_FALSE(system->finished(handle));
    system->update(handle, k_identity, 0.0f, true);
    CHECK(system->particles(handle).size() == 8);
}

TEST_CASE("A looping emitter bursts again each cycle") {
    auto system = make();
    const EmitterHandle handle = emitter(*system, EmitterDesc{.rate = 0.0f,
                                                              .burst = 3,
                                                              .duration = 1.0f,
                                                              .lifetime = {10.0f, 10.0f}});
    for (int step = 0; step < 25; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    // At the start, after 1 s and after 2 s.
    CHECK(system->particles(handle).size() == 9);
}

TEST_CASE("Nothing is born while an emitter isn't emitting") {
    auto system = make();
    const EmitterHandle handle = emitter(*system, EmitterDesc{.rate = 50.0f});
    system->update(handle, k_identity, 0.5f, false);
    CHECK(system->particles(handle).empty());
    system->burst(handle, k_identity, 4);
    CHECK(system->particles(handle).size() == 4);
}

TEST_CASE("The same seed gives the same particles") {
    auto system = make();
    const EmitterDesc desc{.rate = 30.0f,
                           .shape = EmitterShape::Sphere,
                           .extents = {1.0f, 0.0f, 0.0f},
                           .speed = {0.5f, 2.0f},
                           .seed = 7};
    const EmitterHandle first = emitter(*system, desc);
    const EmitterHandle second = emitter(*system, desc);
    for (int step = 0; step < 20; ++step) {
        system->update(first, k_identity, 1.0f / 60.0f, true);
        system->update(second, k_identity, 1.0f / 60.0f, true);
    }
    REQUIRE(system->particles(first).size() == system->particles(second).size());
    REQUIRE_FALSE(system->particles(first).empty());
    CHECK(system->particles(first).back().position.x ==
          system->particles(second).back().position.x);
}

TEST_CASE("Emitters with impossible settings aren't made") {
    auto system = make();
    CHECK_FALSE(system->create_emitter(EmitterDesc{.rate = -1.0f}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.max_particles = 0}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.lifetime = {0.0f, 1.0f}}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.speed = {2.0f, 1.0f}}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.cone_angle = 4.0f}).has_value());
}

TEST_CASE("Curves give a particle's color, opacity, size and speed over its life") {
    auto system = make();
    EmitterDesc desc{.rate = 0.0f, .burst = 1, .lifetime = {1.0f, 1.0f},
                     .speed = {1.0f, 1.0f}, .size = {2.0f, 2.0f}};
    desc.shape = EmitterShape::Cone;
    desc.cone_angle = 0.0f;
    // Red, flaring white at a quarter of its life, then dark.
    desc.color_over_life.keys = {ColorKey{0.0f, core::Vec3{1.0f, 0.0f, 0.0f}},
                                 ColorKey{0.25f, core::Vec3{4.0f, 4.0f, 4.0f}},
                                 ColorKey{1.0f, core::Vec3{0.0f, 0.0f, 0.0f}}};
    desc.color_over_life.count = 3;
    // Fading in, holding, fading out.
    desc.alpha_over_life.keys = {CurveKey{0.0f, 0.0f}, CurveKey{0.2f, 1.0f}, CurveKey{0.8f, 1.0f},
                                 CurveKey{1.0f, 0.0f}};
    desc.alpha_over_life.count = 4;
    // Growing fast, then staying: three times as big from halfway on.
    desc.size_over_life.keys = {CurveKey{0.0f, 1.0f}, CurveKey{0.5f, 3.0f}};
    desc.size_over_life.count = 2;
    // Moving at full speed until halfway, then not at all.
    desc.speed_over_life.keys = {CurveKey{0.5f, 1.0f}, CurveKey{0.5f, 0.0f}};
    desc.speed_over_life.count = 2;
    const EmitterHandle handle = emitter(*system, desc);

    system->update(handle, k_identity, 0.0f, true);
    REQUIRE(system->particles(handle).size() == 1);
    // Born: red, unseen, its size at birth.
    Particle born = system->particles(handle)[0];
    CHECK(born.color.x == Approx(1.0f));
    CHECK(born.color.y == Approx(0.0f));
    CHECK(born.color.w == Approx(0.0f));
    CHECK(born.size == Approx(2.0f));

    // A quarter of its life: the white flare, fully seen, and halfway grown, up 0.25 m.
    system->update(handle, k_identity, 0.25f, true);
    const Particle quarter = system->particles(handle)[0];
    CHECK(quarter.color.x == Approx(4.0f));
    CHECK(quarter.color.z == Approx(4.0f));
    CHECK(quarter.color.w == Approx(1.0f));
    CHECK(quarter.size == Approx(4.0f));
    CHECK(quarter.position.y == Approx(0.25f));

    // Three quarters: a third of the way back to dark, fully grown, and still since halfway.
    system->update(handle, k_identity, 0.25f, true);
    system->update(handle, k_identity, 0.25f, true);
    const Particle late = system->particles(handle)[0];
    CHECK(late.color.x == Approx(4.0f / 3.0f));
    CHECK(late.color.w == Approx(1.0f));
    CHECK(late.size == Approx(6.0f));
    CHECK(late.position.y == Approx(0.5f));
}

TEST_CASE("Curves with keys out of order, outside 0 to 1, or below 0 aren't taken") {
    auto system = make();
    EmitterDesc backwards;
    backwards.size_over_life.keys = {CurveKey{0.5f, 1.0f}, CurveKey{0.2f, 2.0f}};
    backwards.size_over_life.count = 2;
    EmitterDesc late;
    late.alpha_over_life.keys = {CurveKey{1.5f, 1.0f}};
    late.alpha_over_life.count = 1;
    EmitterDesc negative;
    negative.color_over_life.keys = {ColorKey{0.0f, core::Vec3{-1.0f, 0.0f, 0.0f}}};
    negative.color_over_life.count = 1;
    EmitterDesc too_many;
    too_many.speed_over_life.count = k_max_curve_keys + 1;
    for (const EmitterDesc& desc : {backwards, late, negative, too_many}) {
        const core::Result<EmitterHandle> made = system->create_emitter(desc);
        REQUIRE_FALSE(made.has_value());
        CHECK(made.error().message.find("curves") != std::string::npos);
    }
}

TEST_CASE("Flipbook frames play at their rate, looping, or once over a particle's life") {
    auto system = make();
    EmitterDesc at_rate{.rate = 0.0f, .burst = 1, .lifetime = {10.0f, 10.0f}};
    at_rate.frame_columns = 4;
    at_rate.frame_rows = 2;
    at_rate.frame_count = 6;
    at_rate.frame_rate = 10.0f;
    const EmitterHandle looping = emitter(*system, at_rate);
    EmitterDesc over_life = at_rate;
    over_life.frame_rate = 0.0f;
    over_life.lifetime = {2.0f, 2.0f};
    const EmitterHandle once = emitter(*system, over_life);

    // One update moves on by at most a quarter of a second, so longer times take several.
    const auto frame_after = [&](EmitterHandle handle, float seconds) {
        do {
            const float step = std::min(seconds, 0.2f);
            system->update(handle, k_identity, step, true);
            seconds -= step;
        } while (seconds > 0.0f);
        REQUIRE(system->particles(handle).size() == 1);
        return system->particles(handle)[0].frame;
    };
    CHECK(frame_after(looping, 0.0f) == 0);
    CHECK(frame_after(looping, 0.25f) == 2);
    // 10 frames a second for 0.65 s: six frames, then the first again.
    CHECK(frame_after(looping, 0.4f) == 0);
    CHECK(frame_after(once, 0.0f) == 0);
    // Half its life: half of its 6 frames.
    CHECK(frame_after(once, 1.0f) == 3);
    // Its last frame, held to the end.
    CHECK(frame_after(once, 0.99f) == 5);
}

TEST_CASE("Particles start at frames of their own with random_start_frame") {
    auto system = make();
    EmitterDesc desc{.rate = 0.0f, .burst = 64, .lifetime = {10.0f, 10.0f}};
    desc.frame_columns = 4;
    desc.frame_rows = 4;
    desc.frame_rate = 1.0f;
    desc.random_start_frame = true;
    const EmitterHandle handle = emitter(*system, desc);
    system->update(handle, k_identity, 0.0f, true);
    std::set<std::uint32_t> frames;
    for (const Particle& particle : system->particles(handle)) {
        CHECK(particle.frame < 16);
        frames.insert(particle.frame);
    }
    CHECK(frames.size() > 8);
}

TEST_CASE("Flipbooks with no frames, or using more than they have, aren't made") {
    auto system = make();
    EmitterDesc no_columns;
    no_columns.frame_columns = 0;
    EmitterDesc too_many;
    too_many.frame_columns = 2;
    too_many.frame_rows = 2;
    too_many.frame_count = 5;
    EmitterDesc backwards;
    backwards.frame_rate = -1.0f;
    for (const EmitterDesc& desc : {no_columns, too_many, backwards}) {
        CHECK_FALSE(system->create_emitter(desc).has_value());
    }
}

TEST_CASE("Particles keep a trail of where they were, oldest first, up to trail_points") {
    auto system = make();
    EmitterDesc desc{.rate = 0.0f, .burst = 1, .lifetime = {10.0f, 10.0f},
                     .speed = {1.0f, 1.0f}};
    desc.shape = EmitterShape::Cone;
    desc.cone_angle = 0.0f;
    desc.trail_seconds = 0.4f;
    desc.trail_points = 4;
    const EmitterHandle handle = emitter(*system, desc);
    system->update(handle, k_identity, 0.0f, true);
    CHECK(system->trail_lengths(handle).size() == 1);
    CHECK(system->trail_lengths(handle)[0] == 0);
    // A point every 0.1 s, where it was before moving on: at heights 0, 0.1, 0.2...
    for (int step = 0; step < 6; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    REQUIRE(system->trail_lengths(handle)[0] == 4);
    const auto points = system->trail_points(handle);
    REQUIRE(points.size() == 4);
    // The last four of the six: the oldest two have gone.
    CHECK(points[0].y == Approx(0.2f));
    CHECK(points[3].y == Approx(0.5f));
    CHECK(system->particles(handle)[0].position.y == Approx(0.6f));
}

TEST_CASE("Trails keep with their particles as others die") {
    auto system = make();
    EmitterDesc desc{.rate = 0.0f, .burst = 2, .lifetime = {0.25f, 1.0f},
                     .speed = {1.0f, 1.0f}};
    desc.shape = EmitterShape::Cone;
    desc.cone_angle = 0.0f;
    desc.trail_seconds = 0.2f;
    desc.trail_points = 2;
    desc.seed = 3;
    const EmitterHandle handle = emitter(*system, desc);
    system->update(handle, k_identity, 0.0f, true);
    for (int step = 0; step < 5; ++step) {
        system->update(handle, k_identity, 0.1f, true);
    }
    // One has died; the other's trail is still its own, just below it.
    REQUIRE(system->particles(handle).size() == 1);
    REQUIRE(system->trail_lengths(handle).size() == 1);
    REQUIRE(system->trail_lengths(handle)[0] == 2);
    const float height = system->particles(handle)[0].position.y;
    CHECK(system->trail_points(handle)[1].y == Approx(height - 0.1f));
}

TEST_CASE("Trails that are too short, too long or of a negative width aren't made") {
    auto system = make();
    EmitterDesc few;
    few.trail_seconds = 1.0f;
    few.trail_points = 1;
    EmitterDesc many;
    many.trail_seconds = 1.0f;
    many.trail_points = 33;
    EmitterDesc backwards;
    backwards.trail_seconds = -1.0f;
    EmitterDesc thin;
    thin.trail_width = -0.1f;
    for (const EmitterDesc& desc : {few, many, backwards, thin}) {
        const core::Result<EmitterHandle> made = system->create_emitter(desc);
        REQUIRE_FALSE(made.has_value());
        CHECK(made.error().message.find("trail") != std::string::npos);
    }
}
