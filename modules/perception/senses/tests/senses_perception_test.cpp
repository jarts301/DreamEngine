#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/perception/perception.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_perception_senses(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::perception;
using core::Vec3;

core::Result<core::CreatedModule<Perception>> create(const char* settings = "") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_perception_senses(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"senses"};
    return registry.create<Perception>(preference, config);
}

struct Wall final : Sight {
    bool open = true;
    bool clear(std::uint64_t, Vec3, Vec3, std::uint64_t) override {
        return open;
    }
};

// One watcher at the start, who looks along -Z, and one subject.
struct Scene {
    std::unique_ptr<Perception> perception = std::move(create().value().instance);
    Wall wall;
    Watcher watcher{.id = 7, .eyes = {0.0f, 1.6f, 0.0f}};
    std::vector<Vec3> points{{0.0f, 1.6f, -5.0f}};
    Subject subject{.id = 9};
    std::vector<Noise> noises;

    void go(float seconds) {
        subject.points = points;
        for (float at = 0.0f; at < seconds - 1e-4f; at += 0.05f) {
            perception->update(0.05f, {&watcher, 1}, {&subject, 1}, noises, wall);
            noises.clear();
        }
    }
    [[nodiscard]] Awareness known() const {
        const auto all = perception->known(7);
        return all.empty() ? Awareness{} : all.front();
    }
    // How long until it is noticed, up to 20 seconds.
    float time_to_notice() {
        float at = 0.0f;
        while (!known().noticed && at < 20.0f) {
            go(0.05f);
            at += 0.05f;
        }
        return at;
    }
};

} // namespace

TEST_CASE("Someone in plain sight is noticed after a moment, later when far or aside") {
    Scene ahead;
    ahead.go(0.05f);
    CHECK(ahead.known().sees);
    CHECK_FALSE(ahead.known().noticed);
    const float in_front = ahead.time_to_notice();
    CHECK(in_front < 1.5f);

    Scene distant;
    distant.points = {{0.0f, 1.6f, -13.0f}};
    CHECK(distant.time_to_notice() > in_front * 1.5f);
    Scene aside;
    aside.points = {{3.8f, 1.6f, -3.2f}};
    CHECK(aside.time_to_notice() > in_front * 1.5f);
    Scene dark;
    dark.subject.visible = 0.3f;
    CHECK(dark.time_to_notice() > in_front * 2.0f);
}

TEST_CASE("Nobody is seen behind the watcher, too far away, behind a wall or in another group") {
    Scene behind;
    behind.points = {{0.0f, 1.6f, 4.0f}};
    behind.go(3.0f);
    CHECK(behind.known().level == 0.0f);
    // But they are felt this near.
    behind.points = {{0.0f, 1.6f, 1.0f}};
    behind.go(0.05f);
    CHECK(behind.known().noticed);

    Scene distant;
    distant.points = {{0.0f, 1.6f, -15.0f}};
    distant.go(3.0f);
    CHECK(distant.known().level == 0.0f);
    Scene walled;
    walled.wall.open = false;
    walled.go(3.0f);
    CHECK(walled.known().level == 0.0f);
    Scene other;
    other.subject.groups = 2;
    other.watcher.groups = 1;
    other.go(3.0f);
    CHECK(other.known().level == 0.0f);
}

TEST_CASE("A watcher remembers where it last saw someone, and forgets in time") {
    Scene scene;
    scene.go(3.0f);
    REQUIRE(scene.known().noticed);
    scene.wall.open = false;
    scene.points = {{4.0f, 1.6f, -5.0f}};
    scene.go(4.0f);
    CHECK(scene.known().noticed);
    CHECK_FALSE(scene.known().sees);
    CHECK(scene.known().position == Vec3{0.0f, 1.6f, -5.0f});
    CHECK(scene.known().seconds == doctest::Approx(4.0f).epsilon(0.02));
    scene.go(5.0f);
    CHECK_FALSE(scene.known().noticed);
    CHECK(scene.perception->known(7).empty());
}

TEST_CASE("Noises are heard as far as they carry, and less through walls") {
    Scene scene;
    scene.points = {{0.0f, 1.6f, 6.0f}};
    scene.noises = {Noise{.position = {0.0f, 0.0f, 6.0f}, .reach = 10.0f, .subject = 9}};
    scene.go(0.05f);
    CHECK(scene.known().hears);
    CHECK(scene.known().subject == 9);
    CHECK_FALSE(scene.known().noticed);
    CHECK(scene.known().position == Vec3{0.0f, 0.0f, 6.0f});
    // Again and again gives them away.
    for (int i = 0; i < 6; ++i) {
        scene.noises = {Noise{.position = {0.0f, 0.0f, 6.0f}, .reach = 10.0f, .subject = 9}};
        scene.go(0.05f);
    }
    CHECK(scene.known().noticed);

    Scene walled;
    walled.wall.open = false;
    walled.noises = {Noise{.position = {0.0f, 0.0f, 6.0f}, .reach = 10.0f}};
    walled.go(0.05f);
    CHECK(walled.perception->known(7).empty());
    walled.noises = {Noise{.position = {0.0f, 0.0f, 6.0f}, .reach = 20.0f}};
    walled.go(0.05f);
    CHECK(walled.known().hears);
    CHECK(walled.known().subject == 0);
    Scene deaf;
    deaf.watcher.senses.hearing = 0.0f;
    deaf.points = {{0.0f, 1.6f, 6.0f}};
    deaf.noises = {Noise{.position = {0.0f, 0.0f, 2.0f}, .reach = 10.0f}};
    deaf.go(0.05f);
    CHECK(deaf.perception->known(7).empty());
}

TEST_CASE("Watchers can be told, and can be made to forget") {
    Scene scene;
    scene.wall.open = false;
    scene.go(0.05f);
    scene.perception->tell(7, 9, {1.0f, 0.0f, 2.0f});
    scene.go(0.05f);
    CHECK(scene.known().noticed);
    CHECK(scene.known().position == Vec3{1.0f, 0.0f, 2.0f});
    scene.perception->forget(7);
    CHECK(scene.perception->known(7).empty());
    // Those who are gone are forgotten too.
    scene.perception->tell(7, 9, {});
    scene.perception->update(0.05f, {&scene.watcher, 1}, {}, {}, scene.wall);
    CHECK(scene.perception->known(7).empty());
}

TEST_CASE("Mistakes in the settings are refused") {
    CHECK(create("[perception.senses]\nwalls = 0.2\nnoise = 1").has_value());
    CHECK_FALSE(create("[perception.senses]\nwalls = 2").has_value());
    CHECK_FALSE(create("[perception.senses]\nnoise = \"loud\"").has_value());
}
