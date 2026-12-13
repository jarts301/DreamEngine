#pragma once

#include "dream/audio/audio.h"
#include "dream/core/result.h"
#include "dream/runtime/color_filter.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/subtitles.h"
#include "dream/ui/game_ui.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dream::runtime {

class App;
class Audio;
class Consent;
class Display;
class GraphicsQuality;
class Localization;
class Renderer;
class UserInterface;

// What a settings menu changes. Each one is optional: the menu hides the rows of the ones not
// given, as a game without music hides nothing but has no Audio to give.
struct SettingsMenuParts {
    Audio* audio = nullptr;
    Display* display = nullptr;
    Localization* text = nullptr;
    Subtitles* subtitles = nullptr;
    // Whether to offer larger text, for games whose own documents are made for it: see
    // UserInterface::set_text_scale (ADR 0102).
    bool text_size = false;
    // Offers filters for color-blind players over everything it draws (ADR 0103).
    Renderer* renderer = nullptr;
    // Offers the quality presets, or the engine's own choice among them (ADR 0105).
    GraphicsQuality* quality = nullptr;
    // Whether to offer a limit on frames a second, which saves battery and heat: see
    // App::set_frame_limit.
    bool frame_limit = false;
    // Offers the player's answers about their data, for what the game uses it for: analytics, crash
    // reports and personalized ads (ADR 0108). It must be initialized before the menu.
    Consent* consent = nullptr;
    // Whether to show a Controls button, which the game answers by showing its own controls
    // screen: clicking it publishes a ui::UiEvent with the element id "dream_controls".
    bool controls = false;
};

// Published on the App's event bus when the player leaves the settings menu with its Back button,
// so the game can show what was under it.
struct SettingsMenuClosed {};

// A settings menu ready to use (ADR 0101): display mode, resolution and vsync, the music, effects
// and interface volumes, the language, the text's size and subtitles (ADR 0102), filters for
// color-blind players (ADR 0103), the graphics quality and a frame limit (ADR 0105), and what the
// player agrees to about their data (ADR 0108), each applied as the player changes it. The engine
// ships its document, with English and Spanish text; a game adds it to its assets
//
//     dream_add_game(my_game ... ASSETS assets "${DREAM_SETTINGS_MENU_ASSETS}")
//
// and opens it from its own pause or title menu:
//
//     m_settings.initialize(app, m_interface, {.audio = &m_audio, .display = &m_display,
//                                              .text = &m_text});
//     m_settings.open();          // From the game's Settings button.
//
// The menu brings its own font, Lato, with Latin letters only: a language in another script needs
// its font in [localization.fonts] (ADR 0100). The volumes, the language, the text size, the
// subtitles' settings, the color filter and the frame limit are kept in
// user:/settings/preferences.toml, and applied again by initialize on the next run; Display,
// GraphicsQuality and Consent keep their own settings. The document's look is the game's to
// change: a copy of it, with the same element ids, can be passed to initialize.
//
//     [settings_menu]
//     keep = false        # Not to read or keep the player's choices, as screenshot checks do.
class SettingsMenu {
public:
    static constexpr std::string_view k_document = "assets:/dream/settings_menu.rml";
    static constexpr std::string_view k_preferences_path = "user:/settings/preferences.toml";

    SettingsMenu() = default;
    ~SettingsMenu();

    SettingsMenu(const SettingsMenu&) = delete;
    SettingsMenu& operator=(const SettingsMenu&) = delete;

    // Loads the document, hidden, and applies the player's saved volumes and language. The parts
    // must be initialized already and outlive this object. Fails if the document doesn't load.
    [[nodiscard]] core::Result<void> initialize(App& app, UserInterface& interface,
                                                const SettingsMenuParts& parts,
                                                std::string_view document = k_document);

    // Shows the menu with the settings in use.
    void open();
    // Hides the menu, as the game does when the player backs out with a gamepad or Escape.
    void close();
    [[nodiscard]] bool is_open() const;

    [[nodiscard]] ui::DocumentHandle document() const noexcept {
        return m_document;
    }

    // The name of a language in itself, such as "Español" for "es": the text of the key
    // "dream.language.<tag>" if the game has it, else the engine's own list, else the tag.
    [[nodiscard]] std::string language_name(std::string_view tag) const;

    // The player's choices as kept between runs.
    struct Preferences {
        std::array<std::optional<float>, static_cast<std::size_t>(audio::Bus::Count)> volumes;
        std::optional<std::string> language;
        std::optional<float> text_scale;
        std::optional<bool> subtitles;
        std::optional<SubtitleSize> subtitle_size;
        std::optional<ColorVision> color_vision;
        std::optional<float> color_strength;
        std::optional<std::uint32_t> frame_limit;
    };
    [[nodiscard]] static core::Result<Preferences> parse(std::string_view text);
    [[nodiscard]] static std::string format(const Preferences& preferences);

private:
    void on_event(const ui::UiEvent& event);
    // Shows each row's value, and hides the rows of what can't be changed here.
    void refresh();
    void next_display_mode();
    void next_resolution();
    void next_language();
    void next_text_size();
    void next_subtitle_size();
    void next_color_vision();
    void next_quality();
    void next_frame_limit();
    void set_color_strength(std::string_view value);
    void apply(const Preferences& preferences);
    void set_volume(audio::Bus bus, std::string_view value);
    void save();
    // The text of `key` in the language in use, or `english` without it.
    [[nodiscard]] std::string label(std::string_view key, std::string_view english) const;
    void set_text(std::string_view id, std::string_view text);
    void show_row(std::string_view id, bool shown);

    App* m_app = nullptr;
    UserInterface* m_interface = nullptr;
    SettingsMenuParts m_parts;
    ui::DocumentHandle m_document;
    bool m_keep = true;
    std::optional<Subscription> m_ui_events;
    std::optional<Subscription> m_language_changed;
    std::optional<Subscription> m_quality_changed;
    std::optional<Subscription> m_mode_changed;
    std::optional<Subscription> m_consent_changed;
};

} // namespace dream::runtime
