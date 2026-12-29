#include "dream/runtime/interactions.h"

#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <functional>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;

namespace {

// The first of them, whatever the player does.
class First final : public interaction::Interaction {
public:
    std::optional<std::size_t> choose(const interaction::Player&,
                                      std::span<const interaction::Candidate> candidates,
                                      std::optional<std::uint64_t>) const override {
        return candidates.empty() ? std::nullopt : std::optional<std::size_t>(0);
    }
};

struct Use final : Game {
    Interactions interactions;
    std::vector<std::string> used;
    Subscription subscription;
    std::function<void(App&, Use&)> play;

    core::Result<void> on_start(App& app) override {
        REQUIRE(interactions.initialize(app, std::make_unique<First>()).has_value());
        subscription = app.events().subscribe<Interacted>([this](const Interacted& event) {
            used.push_back(event.action);
            // As a key that is taken.
            if (event.action == "take") {
                event.world->destroy_entity(event.entity);
            }
        });
        play(app, *this);
        app.request_quit();
        return {};
    }
    void on_update(App&, const core::FrameTime&) override {}

    void frame(World& world, bool down, Vec3 at = {}) {
        interactions.update(world, {.position = at}, k_no_entity, down, 0.1f);
    }
};

void run(std::function<void(App&, Use&)> play) {
    FakeState state;
    Use game;
    game.play = std::move(play);
    const core::Config config = core::Config::parse("").value();
    App app(std::make_unique<FakePlatform>(state), config);
    REQUIRE(app.run(game).has_value());
}

} // namespace

TEST_CASE("Interactions use what is in reach once for each press") {
    run([](App& app, Use& game) {
        auto loaded = app.scenes().parse(R"(
[entities.lever.transform]
position = [0, 0, -1]
[entities.lever.interactable]
action = "pull"
)");
        REQUIRE(loaded.has_value());
        World& world = *loaded.value();
        const Entity lever = world.find("lever");
        game.frame(world, false);
        CHECK(game.interactions.current() == lever);
        CHECK(game.used.empty());
        game.frame(world, true);
        game.frame(world, true);
        CHECK(game.used.size() == 1);
        game.frame(world, false);
        game.frame(world, true);
        CHECK(game.used == std::vector<std::string>{"pull", "pull"});

        // Walking up to it with the button down uses nothing.
        game.frame(world, false, Vec3{0.0f, 0.0f, 5.0f});
        CHECK(game.interactions.current() == k_no_entity);
        game.frame(world, true, Vec3{0.0f, 0.0f, 5.0f});
        game.frame(world, true);
        CHECK(game.interactions.current() == lever);
        CHECK(game.used.size() == 2);

        world.registry().get<Interactable>(lever).enabled = false;
        game.frame(world, false);
        CHECK(game.interactions.current() == k_no_entity);
    });
}

TEST_CASE("Interactions wait while the button is held") {
    run([](App& app, Use& game) {
        auto loaded = app.scenes().parse(R"(
[entities.key.interactable]
action = "take"
hold_seconds = 0.35
)");
        REQUIRE(loaded.has_value());
        World& world = *loaded.value();
        game.frame(world, true);
        game.frame(world, true);
        CHECK(game.interactions.progress() == doctest::Approx(0.1f / 0.35f));
        // Let go too soon, it begins again.
        game.frame(world, false);
        CHECK(game.interactions.progress() == 0.0f);
        for (int frame = 0; frame < 4; ++frame) {
            game.frame(world, true);
        }
        CHECK(game.used.empty());
        game.frame(world, true);
        CHECK(game.used == std::vector<std::string>{"take"});
        CHECK(game.interactions.progress() == 0.0f);
        // It is gone.
        game.frame(world, true);
        CHECK(game.interactions.current() == k_no_entity);
    });
}

TEST_CASE("Interactions say what is wrong in a scene") {
    run([](App& app, Use&) {
        for (const char* setting :
             {"reach = 0", "hold_seconds = -1", "action = 3", "text = \"a\""}) {
            CAPTURE(setting);
            CHECK_FALSE(app.scenes()
                            .parse(std::string("[entities.a.interactable]\n") + setting)
                            .has_value());
        }
    });
}
