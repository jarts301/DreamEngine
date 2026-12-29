#pragma once

#include "dream/core/result.h"
#include "dream/platform/platform.h"
#include "dream/runtime/event_bus.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dream::runtime {

class App;

// How the game takes the screen, as a settings menu shows it.
struct DisplaySettings {
    platform::DisplayMode mode = platform::DisplayMode::Windowed;
    // The window's size in window units for Windowed, and the screen's resolution for Fullscreen;
    // Borderless ignores them. 0 keeps the window's size, or takes the first of
    // Display::resolutions.
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // For Fullscreen: the refresh rate to pick among the resolution's; 0 takes any.
    float refresh_rate = 0.0f;
    // Whether frames wait for the screen's refresh, which keeps pictures from tearing.
    bool vsync = true;

    friend bool operator==(const DisplaySettings&, const DisplaySettings&) = default;
};

// Display modes and vsync, chosen while the game runs and remembered between runs (ADR 0099).
// The project sets what a first run uses:
//
//     [display]
//     mode = "windowed"        # Or "borderless" or "fullscreen".
//     width = 1920             # For "fullscreen", the resolution; see resolutions() if unset.
//     height = 1080
//     vsync = true
//
//     m_display.initialize(app);                    // In on_start: the player's last choice.
//     auto settings = m_display.settings();
//     settings.mode = platform::DisplayMode::Borderless;
//     m_display.apply(settings);                    // Takes effect at once, and is saved.
//
// The player's choice is kept in user:/settings/display.toml. On phones and tablets the game
// always fills the screen, so only vsync applies there. A mode the player chooses with the
// system's own controls, such as a Mac's green button, is taken as their choice too (ADR 0107).
class Display {
public:
    static constexpr std::string_view k_settings_path = "user:/settings/display.toml";

    Display() = default;

    Display(const Display&) = delete;
    Display& operator=(const Display&) = delete;

    // Applies the player's saved settings, or the project's on a first run. Settings the screen
    // can no longer show, as after changing monitors, fall back to the project's, then to a
    // window; that isn't a failure. Fails only for a project setting that doesn't read.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // Changes the display mode and vsync at once, and saves them for the next run. Fails, keeping
    // the settings it had, if the screen can't show them.
    [[nodiscard]] core::Result<void> apply(const DisplaySettings& settings);

    [[nodiscard]] const DisplaySettings& settings() const noexcept {
        return m_settings;
    }

    // Whether the game can choose its display mode here: desktops, not phones.
    [[nodiscard]] bool supports_modes() const;

    // The screen's resolutions for Fullscreen, in pixels: first the one a size of 0 takes, which is
    // the largest or, on a dense screen such as a Retina one, the desktop's; then largest first.
    [[nodiscard]] std::vector<platform::Resolution> resolutions() const;

    // Whether frames really don't wait for the refresh, when vsync is off: some screens, such as
    // many phones', always wait.
    [[nodiscard]] bool vsync_off_works() const noexcept {
        return m_vsync_off_works;
    }

    // Reads and writes the saved settings' format.
    [[nodiscard]] static core::Result<DisplaySettings> parse(std::string_view text);
    [[nodiscard]] static std::string format(const DisplaySettings& settings);

private:
    [[nodiscard]] core::Result<void> show(const DisplaySettings& settings);

    // The system's own controls changed the mode.
    void changed(platform::DisplayMode mode);

    App* m_app = nullptr;
    DisplaySettings m_settings;
    bool m_vsync_off_works = false;
    std::optional<Subscription> m_mode_changed;
};

} // namespace dream::runtime
