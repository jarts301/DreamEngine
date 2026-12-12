#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "dream/runtime/display.h"
#include "fake_device.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using platform::DisplayMode;

namespace {

std::vector<std::byte> bytes(std::string_view text) {
    const auto* const data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

std::string text_of(const std::vector<std::byte>& data) {
    return {reinterpret_cast<const char*>(data.data()), data.size()};
}

struct Run {
    FakeState state;
    FakeDeviceState device;
    core::Config config;
    std::unique_ptr<App> app;

    explicit Run(std::string_view text = "", bool desktop = true)
        : config(core::Config::parse(text).value()) {
        state.display_modes = desktop;
        state.resolutions = {{2560, 1440, 144.0f}, {1920, 1080, 60.0f}, {1280, 720, 60.0f}};
        app = std::make_unique<App>(std::make_unique<FakePlatform>(state), config,
                                    std::make_unique<FakeDevice>(device));
    }
};

} // namespace

TEST_CASE("Display's saved settings read back as written") {
    const DisplaySettings settings{.mode = DisplayMode::Fullscreen,
                                   .width = 1920,
                                   .height = 1080,
                                   .refresh_rate = 59.94f,
                                   .vsync = false};
    const core::Result<DisplaySettings> read = Display::parse(Display::format(settings));
    REQUIRE(read.has_value());
    CHECK(read.value() == settings);

    CHECK_FALSE(Display::parse("mode = \"maximized\"").has_value());
    CHECK_FALSE(Display::parse("width = -1").has_value());
    CHECK_FALSE(Display::parse("vsync = 1").has_value());
    CHECK_FALSE(Display::parse("mode = ").has_value());
}

TEST_CASE("Display starts with the project's settings on a first run") {
    Run run("[display]\nmode = \"fullscreen\"\nwidth = 1920\nheight = 1080\nvsync = false\n");
    Display display;
    REQUIRE(display.initialize(*run.app).has_value());
    REQUIRE(run.state.display_mode_calls.size() == 1);
    CHECK(run.state.display_mode_calls[0].first == DisplayMode::Fullscreen);
    CHECK(run.state.display_mode_calls[0].second.width == 1920);
    CHECK(display.settings().mode == DisplayMode::Fullscreen);
    CHECK(run.device.vsync == false);
    CHECK(display.vsync_off_works());
    CHECK(display.supports_modes());
    CHECK(display.resolutions().size() == 3);
    // Nothing is saved until the player chooses.
    CHECK_FALSE(run.state.user_files.contains("settings/display.toml"));
}

TEST_CASE("Display applies the player's choice at once and keeps it for the next run") {
    Run run;
    Display display;
    REQUIRE(display.initialize(*run.app).has_value());
    CHECK(display.settings() == DisplaySettings{});
    CHECK(run.device.vsync == true);

    const DisplaySettings borderless{.mode = DisplayMode::Borderless, .vsync = false};
    REQUIRE(display.apply(borderless).has_value());
    CHECK(run.state.display_mode_calls.back().first == DisplayMode::Borderless);
    CHECK(run.device.vsync == false);
    REQUIRE(run.state.user_files.contains("settings/display.toml"));
    CHECK(text_of(run.state.user_files["settings/display.toml"]).find("mode = \"borderless\"") !=
          std::string::npos);

    // The next run starts as the player left it, whatever the project says.
    Run next("[display]\nmode = \"fullscreen\"\n");
    next.state.user_files = run.state.user_files;
    Display again;
    REQUIRE(again.initialize(*next.app).has_value());
    CHECK(again.settings() == borderless);
    CHECK(next.state.display_mode_calls.back().first == DisplayMode::Borderless);
}

TEST_CASE("Display refuses a resolution the screen lacks, keeping what it had") {
    Run run;
    Display display;
    REQUIRE(display.initialize(*run.app).has_value());
    const DisplaySettings missing{.mode = DisplayMode::Fullscreen, .width = 800, .height = 600};
    CHECK_FALSE(display.apply(missing).has_value());
    CHECK(display.settings() == DisplaySettings{});
    CHECK(run.state.display_mode_calls.back().first == DisplayMode::Windowed);
    CHECK_FALSE(run.state.user_files.contains("settings/display.toml"));
}

TEST_CASE("Display falls back when the saved settings no longer fit the screen") {
    SUBCASE("a resolution the new screen lacks falls back to the project's") {
        Run run("[display]\nmode = \"borderless\"\n");
        run.state.user_files["settings/display.toml"] =
            bytes("mode = \"fullscreen\"\nwidth = 3840\nheight = 2160\n");
        Display display;
        REQUIRE(display.initialize(*run.app).has_value());
        CHECK(display.settings().mode == DisplayMode::Borderless);
    }
    SUBCASE("a damaged file is ignored") {
        Run run;
        run.state.user_files["settings/display.toml"] = bytes("mode = \"sideways\"");
        Display display;
        REQUIRE(display.initialize(*run.app).has_value());
        CHECK(display.settings() == DisplaySettings{});
    }
    SUBCASE("a project resolution the screen lacks falls back to a window") {
        Run run("[display]\nmode = \"fullscreen\"\nwidth = 640\nheight = 480\nvsync = false\n");
        Display display;
        REQUIRE(display.initialize(*run.app).has_value());
        CHECK(display.settings() == DisplaySettings{.vsync = false});
    }
}

TEST_CASE("Display reports project settings that don't read") {
    Run run("[display]\nmode = \"tiny\"\n");
    Display display;
    CHECK_FALSE(display.initialize(*run.app).has_value());
}

TEST_CASE("Display on phones only changes vsync") {
    Run run("", false);
    run.device.vsync_can_stop = false;
    Display display;
    REQUIRE(display.initialize(*run.app).has_value());
    CHECK_FALSE(display.supports_modes());
    CHECK(display.resolutions().empty());
    REQUIRE(display.apply(DisplaySettings{.mode = DisplayMode::Fullscreen, .vsync = false})
                .has_value());
    CHECK(run.state.display_mode_calls.empty());
    CHECK(run.device.vsync == false);
    CHECK_FALSE(display.vsync_off_works());
}

TEST_CASE("Display follows and saves a mode chosen with the system's controls") {
    Run run("[display]\nwidth = 1280\nheight = 720\n");
    Display display;
    REQUIRE(display.initialize(*run.app).has_value());
    const std::size_t calls = run.state.display_mode_calls.size();

    // A Mac's green button.
    run.state.display_mode = DisplayMode::Borderless;
    run.app->events().publish(platform::DisplayModeChanged{DisplayMode::Borderless});
    CHECK(display.settings().mode == DisplayMode::Borderless);
    CHECK(display.settings().width == 1280);
    CHECK(run.state.display_mode_calls.size() == calls);
    const std::string saved = text_of(run.state.user_files.at("settings/display.toml"));
    CHECK(Display::parse(saved).value().mode == DisplayMode::Borderless);

    // An event left from a change of the game's own, which has already gone on to another mode.
    REQUIRE(display.apply(DisplaySettings{.mode = DisplayMode::Fullscreen}).has_value());
    run.app->events().publish(platform::DisplayModeChanged{DisplayMode::Windowed});
    CHECK(display.settings().mode == DisplayMode::Fullscreen);
}
