#pragma once

#include "dream/core/result.h"
#include "dream/ui/game_ui.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class UserInterface;

enum class SubtitleSize : std::uint8_t { Small, Medium, Large };

// "small", "medium" and "large", as configuration files have them.
[[nodiscard]] std::string_view to_string(SubtitleSize size) noexcept;
[[nodiscard]] std::optional<SubtitleSize> parse_subtitle_size(std::string_view name) noexcept;

// What is said in a game, written at the bottom of the screen for players who can't hear it
// (ADR 0102). The game says when: as it plays a voice, or instead of one.
//
//     m_subtitles.initialize(app, m_interface);                        // In on_start.
//     m_subtitles.show(m_text.text("door.locked"), {.speaker = "Ana"});
//     m_subtitles.show(line, {.seconds = voice_length});
//     m_subtitles.update(delta);                                       // In on_update.
//
// Up to three lines show at once, the newest lowest, and each leaves once its time is up. A game
// that pauses doesn't call update, so its lines wait. The engine ships the document with its
// settings menu, whose rows turn subtitles on and off and size them (ADR 0101). They are on for
// a first run, unless the project says otherwise:
//
//     [subtitles]
//     enabled = true
//     size = "medium"             # Or "small" or "large".
//
// Destroy this before the interface.
class Subtitles {
public:
    static constexpr std::string_view k_document = "assets:/dream/subtitles.rml";
    static constexpr std::size_t k_lines = 3;

    struct Options {
        // Who says it, shown before the text in another color.
        std::string_view speaker;
        // How long it shows; unset, long enough to read it.
        std::optional<float> seconds;
    };

    Subtitles() = default;
    Subtitles(const Subtitles&) = delete;
    Subtitles& operator=(const Subtitles&) = delete;

    // Loads the document and shows it, empty. Documents shown later are drawn over it, so
    // initialize this before loading the game's menus. Fails if the document doesn't load or a
    // project setting doesn't read.
    [[nodiscard]] core::Result<void> initialize(App& app, UserInterface& interface,
                                                std::string_view document = k_document);

    // Shows a line, in the player's language already. The oldest leaves to make room. While
    // subtitles are off the line is kept, so turning them on in the middle of it shows it.
    void show(std::string_view text, const Options& options = {});

    // Takes every line away, as when a scene is skipped.
    void clear();

    // Takes away the lines whose time is up.
    void update(float delta_seconds);

    void set_enabled(bool enabled);
    [[nodiscard]] bool enabled() const noexcept {
        return m_enabled;
    }

    void set_size(SubtitleSize size);
    [[nodiscard]] SubtitleSize size() const noexcept {
        return m_size;
    }

    // The lines in use, whether or not subtitles are on.
    [[nodiscard]] std::size_t line_count() const noexcept {
        return m_lines.size();
    }

    // How long a text takes to read: 15 characters a second and a second to notice it, from 1.5
    // to 8 seconds.
    [[nodiscard]] static float reading_seconds(std::string_view text) noexcept;

private:
    struct Line {
        std::string speaker;
        std::string text;
        float seconds_left = 0.0f;
    };

    void refresh();

    UserInterface* m_interface = nullptr;
    ui::DocumentHandle m_document;
    // Oldest first.
    std::vector<Line> m_lines;
    bool m_enabled = true;
    SubtitleSize m_size = SubtitleSize::Medium;
};

} // namespace dream::runtime
