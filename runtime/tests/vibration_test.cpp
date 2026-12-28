#include "dream/core/module_project.h"
#include "dream/runtime/app.h"
#include "dream/vibration/vibration.h"

#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

std::vector<std::pair<float, std::uint32_t>>* g_felt = nullptr;

class RecordingVibration final : public vibration::Vibration {
public:
    bool available() const override {
        return true;
    }
    bool vibrate(float strength, std::uint32_t milliseconds) override {
        g_felt->emplace_back(strength, milliseconds);
        return true;
    }
};

core::Result<void> register_recording(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<vibration::Vibration>{
        .name = "recording",
        .create = [](const core::Config&) -> core::Result<std::unique_ptr<vibration::Vibration>> {
            return std::unique_ptr<vibration::Vibration>{std::make_unique<RecordingVibration>()};
        },
    });
}

// Vibrates as it starts, which is before the first frame, and quits.
class ShakyGame final : public Game {
public:
    core::Result<void> on_start(App& app) override {
        could = app.can_vibrate();
        did = app.vibrate(0.5f, 40);
        return {};
    }
    void on_update(App& app, const core::FrameTime&) override {
        app.request_quit();
    }
    bool could = false;
    bool did = false;
};

} // namespace

TEST_CASE("A game vibrates the phone through the project's module") {
    std::vector<std::pair<float, std::uint32_t>> felt;
    g_felt = &felt;
    core::Result<core::ModuleProject> project =
        core::ModuleProject::load(core::ModuleProjectDefinition{
            "test", "[modules.test]\nvibration = [\"recording\"]\n", &register_recording});
    REQUIRE(project.has_value());
    FakeState platform;
    platform.script = {k_end_of_frame, k_end_of_frame};
    App app(std::make_unique<FakePlatform>(platform), project.value().config(), nullptr,
            &project.value());
    ShakyGame game;
    REQUIRE(app.run(game).has_value());
    CHECK(game.could);
    CHECK(game.did);
    CHECK(felt == std::vector<std::pair<float, std::uint32_t>>{{0.5f, 40u}});
    g_felt = nullptr;
}

TEST_CASE("Without a vibration module, a game that vibrates still runs") {
    const core::Config config = core::Config::parse("").value();
    FakeState platform;
    platform.script = {k_end_of_frame, k_end_of_frame};
    App app(std::make_unique<FakePlatform>(platform), config);
    ShakyGame game;
    REQUIRE(app.run(game).has_value());
    CHECK_FALSE(game.could);
    CHECK_FALSE(game.did);
}

TEST_CASE("A phone's bars are hidden only when the project asks") {
    for (const auto& [setting, hidden] :
         {std::pair{"", false}, std::pair{"[app]\nhide_system_bars = false", false},
          std::pair{"[app]\nhide_system_bars = true", true}}) {
        const core::Config config = core::Config::parse(setting).value();
        FakeState platform;
        platform.script = {k_end_of_frame, k_end_of_frame};
        App app(std::make_unique<FakePlatform>(platform), config);
        ShakyGame game;
        REQUIRE(app.run(game).has_value());
        CHECK(platform.window->hide_system_bars == hidden);
    }

    const core::Config wrong = core::Config::parse("[app]\nhide_system_bars = \"yes\"").value();
    FakeState platform;
    App app(std::make_unique<FakePlatform>(platform), wrong);
    ShakyGame game;
    const core::Result<void> run = app.run(game);
    REQUIRE_FALSE(run.has_value());
    CHECK(run.error().message.find("app.hide_system_bars") != std::string::npos);
}
