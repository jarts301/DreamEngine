#include "dream/runtime/display.h"

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/app.h"
#include "dream/runtime/virtual_file_system.h"

#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

std::string_view mode_name(platform::DisplayMode mode) {
    switch (mode) {
    case platform::DisplayMode::Windowed:
        return "windowed";
    case platform::DisplayMode::Borderless:
        return "borderless";
    case platform::DisplayMode::Fullscreen:
        return "fullscreen";
    }
    return "windowed";
}

// Reads the settings under `prefix`, such as "display." in dream.toml, over `settings`.
core::Result<DisplaySettings> read(const core::Config& config, std::string_view prefix,
                                   DisplaySettings settings) {
    const auto key = [&](std::string_view name) { return std::format("{}{}", prefix, name); };
    const auto invalid = [&](std::string_view name, std::string_view what) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting '{}' must be {}", key(name), what)};
    };
    if (config.contains(key("mode"))) {
        const std::optional<std::string_view> mode = config.get_string(key("mode"));
        if (mode == "windowed") {
            settings.mode = platform::DisplayMode::Windowed;
        } else if (mode == "borderless") {
            settings.mode = platform::DisplayMode::Borderless;
        } else if (mode == "fullscreen") {
            settings.mode = platform::DisplayMode::Fullscreen;
        } else {
            return invalid("mode", "\"windowed\", \"borderless\" or \"fullscreen\"");
        }
    }
    for (const auto& [name, field] :
         {std::pair{"width", &settings.width}, std::pair{"height", &settings.height}}) {
        if (config.contains(key(name))) {
            const std::optional<std::int64_t> value = config.get_int(key(name));
            if (!value.has_value() || *value < 0 || *value > 65535) {
                return invalid(name, "a size from 0 to 65535");
            }
            *field = static_cast<std::uint32_t>(*value);
        }
    }
    if (config.contains(key("refresh_rate"))) {
        const std::optional<double> rate = config.get_float(key("refresh_rate"));
        if (!rate.has_value() || *rate < 0.0 || *rate > 1000.0) {
            return invalid("refresh_rate", "a rate from 0 to 1000");
        }
        settings.refresh_rate = static_cast<float>(*rate);
    }
    if (config.contains(key("vsync"))) {
        const std::optional<bool> vsync = config.get_bool(key("vsync"));
        if (!vsync.has_value()) {
            return invalid("vsync", "true or false");
        }
        settings.vsync = *vsync;
    }
    return settings;
}

} // namespace

core::Result<DisplaySettings> Display::parse(std::string_view text) {
    const core::Result<core::Config> config = core::Config::parse(text);
    if (!config.has_value()) {
        return config.error();
    }
    return read(config.value(), "", DisplaySettings{});
}

std::string Display::format(const DisplaySettings& settings) {
    return std::format("# The player's display settings (ADR 0099).\n"
                       "mode = \"{}\"\nwidth = {}\nheight = {}\nrefresh_rate = {}\nvsync = {}\n",
                       mode_name(settings.mode), settings.width, settings.height,
                       settings.refresh_rate, settings.vsync);
}

core::Result<void> Display::initialize(App& app) {
    m_app = &app;
    const core::Result<DisplaySettings> project = read(app.config(), "display.", DisplaySettings{});
    if (!project.has_value()) {
        return project.error();
    }

    // The player's choice, unless there is none or it doesn't read.
    DisplaySettings chosen = project.value();
    const core::Result<std::vector<std::byte>> saved = app.files().read(k_settings_path);
    if (saved.has_value()) {
        const core::Result<DisplaySettings> player = parse(std::string_view(
            reinterpret_cast<const char*>(saved.value().data()), saved.value().size()));
        if (player.has_value()) {
            chosen = player.value();
        } else {
            DREAM_LOG_WARNING("Ignoring the saved display settings: {}", player.error().message);
        }
    }

    m_mode_changed = app.events().subscribe<platform::DisplayModeChanged>(
        [this](const platform::DisplayModeChanged& event) { changed(event.mode); });

    for (const DisplaySettings& candidate :
         {chosen, project.value(), DisplaySettings{.vsync = project.value().vsync}}) {
        const core::Result<void> shown = show(candidate);
        if (shown.has_value()) {
            DREAM_LOG_INFO("Display: {}, vsync {}",
                           !supports_modes() ? std::string("filling the screen")
                           : m_settings.mode == platform::DisplayMode::Borderless
                               ? std::string("borderless")
                               : std::format("{} {}x{}", mode_name(m_settings.mode),
                                             m_settings.width, m_settings.height),
                           m_settings.vsync ? "on" : "off");
            return {};
        }
        DREAM_LOG_WARNING("Could not show the display settings, so trying others: {}",
                          shown.error().message);
    }
    return {};
}

void Display::changed(platform::DisplayMode event_mode) {
    if (m_app == nullptr) {
        return;
    }
    // The window's mode now: a change of the game's own sends events on its way, such as leaving
    // full screen before taking it again at another resolution, which are over by now.
    const platform::DisplayMode mode = m_app->platform().display_mode().value_or(event_mode);
    if (mode == m_settings.mode) {
        return;
    }
    DREAM_LOG_INFO("Display: {}, chosen with the system's controls", mode_name(mode));
    m_settings.mode = mode;
    const std::string text = format(m_settings);
    if (const core::Result<void> written =
            m_app->files().write(k_settings_path, std::as_bytes(std::span(text)));
        !written.has_value()) {
        DREAM_LOG_WARNING("Could not save the display settings: {}", written.error().message);
    }
}

core::Result<void> Display::apply(const DisplaySettings& settings) {
    if (m_app == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Display isn't initialized"};
    }
    const DisplaySettings previous = m_settings;
    if (const core::Result<void> shown = show(settings); !shown.has_value()) {
        // Back to what worked, so a refused change leaves the game as it was.
        (void)show(previous);
        return shown;
    }
    const std::string text = format(m_settings);
    return m_app->files().write(k_settings_path, std::as_bytes(std::span(text)));
}

core::Result<void> Display::show(const DisplaySettings& settings) {
    platform::Platform& platform = m_app->platform();
    if (platform.supports_display_modes()) {
        const core::Result<void> set = platform.set_display_mode(
            settings.mode, platform::Resolution{.width = settings.width,
                                                .height = settings.height,
                                                .refresh_rate = settings.refresh_rate});
        if (!set.has_value()) {
            return set;
        }
    }
    rhi::Device* const device = m_app->device();
    const bool vsync_done = device != nullptr ? device->set_vsync(settings.vsync) : true;
    m_vsync_off_works = !settings.vsync && vsync_done;
    m_settings = settings;
    return {};
}

bool Display::supports_modes() const {
    return m_app != nullptr && m_app->platform().supports_display_modes();
}

std::vector<platform::Resolution> Display::resolutions() const {
    if (m_app == nullptr) {
        return {};
    }
    return m_app->platform().fullscreen_resolutions();
}

} // namespace dream::runtime
