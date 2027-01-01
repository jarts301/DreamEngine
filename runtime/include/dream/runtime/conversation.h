#pragma once

#include "dream/core/result.h"
#include "dream/dialogue/dialogue.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class Localization;
class VirtualFileSystem;

// Something said, or a choice, as the player reads it.
struct Said {
    // Who says it, in the player's language, and as the story names them, such as to find their
    // picture. Empty when nobody does.
    std::string speaker;
    std::string speaker_id;
    std::string text;
    std::vector<std::string> tags;

    // What a tag such as "voice: guard_1" says after its name: here "guard_1" for "voice". Valid as
    // long as this.
    [[nodiscard]] std::optional<std::string_view> tag(std::string_view name) const;
};

// What people say to each other, and what the player answers, by the project's dialogue module
// (ADR 0196). Typical use:
//
//     on_start:   talk.initialize(app, &text);
//                 talk.open("assets:/dialogue/house.ink");
//                 talk.set_function("give", [this](std::span<const dialogue::Value> what) { ... });
//     the player talks to the guard:
//                 talk.start("guard");
//     on_update:  talk.update(seconds);
//                 if (talk.is_talking()) { ... show talk.line(), talk.shown() and talk.choices() }
//     a press:    talk.advance();   or   talk.choose(1);
//     saving:     saves.save("talk", talk.save().value());
//
// A line "Guard: Who are you?" is said by "Guard". A tag "speaker: guard" says so too.
//
// A tag "id: who" gives a line a name to translate it by: where the localization has a message
// "who" it is shown in place of the story's own text, and {name} in it stands for the story's
// variable `name`. A speaker's name is translated by itself in the same way.
class Conversation {
public:
    struct Options {
        // How quickly a line's letters come. 0 for all at once.
        float letters_per_second = 45.0f;
    };

    Conversation() = default;
    ~Conversation();
    Conversation(const Conversation&) = delete;
    Conversation& operator=(const Conversation&) = delete;

    // `text` may be null, and must outlive this otherwise. Fails if the project lists no module.
    [[nodiscard]] core::Result<void> initialize(App& app, const Localization* text = nullptr);
    [[nodiscard]] core::Result<void> initialize(App& app, const Localization* text,
                                                std::unique_ptr<dialogue::Dialogue> module);

    // Reads a story, in place of the one before, whose variables are gone. The path names the file
    // the writer wrote, which the build may have made into another.
    [[nodiscard]] core::Result<void> open(std::string_view path);
    void close();

    // What the story can ask the game. Kept for the stories opened later too.
    void set_function(std::string_view name, dialogue::Function function);

    // Begins at a place in the story, with its first line.
    [[nodiscard]] core::Result<void> start(std::string_view place);
    // Ends it at once, as when the player walks away.
    void stop();
    [[nodiscard]] bool is_talking() const noexcept {
        return m_talking;
    }

    // What is said now. It stays while the player chooses.
    [[nodiscard]] const Said& line() const noexcept {
        return m_line;
    }
    // Another number each time something new is said, and as it ends.
    [[nodiscard]] std::uint64_t turn() const noexcept {
        return m_turn;
    }
    // As much of its text as has come yet.
    [[nodiscard]] std::string_view shown() const noexcept;
    [[nodiscard]] bool is_all_shown() const noexcept;

    // What the player can answer, once the line has all come.
    [[nodiscard]] std::span<const Said> choices() const noexcept;

    // Shows the rest of the line, or else goes on to the next, or ends. Does nothing while there is
    // something to choose.
    void advance();
    // Takes a choice. False if there is none of that number.
    bool choose(std::size_t index);

    // Letters come as time passes.
    void update(float seconds);

    void set_options(const Options& options) noexcept {
        m_options = options;
    }
    [[nodiscard]] const Options& options() const noexcept {
        return m_options;
    }

    // The story's variables, such as whether the player has met someone. False, with a line in the
    // log, when it has none of that name or of another kind.
    bool set(std::string_view name, const dialogue::Value& value);
    [[nodiscard]] std::optional<dialogue::Value> get(std::string_view name) const;
    // Whether that one is true.
    [[nodiscard]] bool is_set(std::string_view name) const;

    // The story's variables and what was said, for the game's save. Between conversations: saving
    // in the middle of one fails.
    [[nodiscard]] core::Result<std::vector<std::byte>> save() const;
    // Fails, changing nothing, when it is damaged. Ends the conversation otherwise.
    [[nodiscard]] core::Result<void> load(std::span<const std::byte> saved);

private:
    // Takes the next line from the story, and the choices after it, or ends.
    void go_on();
    [[nodiscard]] Said read(const dialogue::Line& line) const;
    [[nodiscard]] std::string fill(std::string_view message) const;

    struct Named {
        std::string name;
        dialogue::Function function;
    };

    std::unique_ptr<dialogue::Dialogue> m_module;
    const VirtualFileSystem* m_files = nullptr;
    const Localization* m_text = nullptr;
    dialogue::StoryHandle m_story;
    bool m_open = false;
    std::string m_path;
    std::vector<Named> m_functions;
    Options m_options;

    bool m_talking = false;
    std::uint64_t m_turn = 0;
    Said m_line;
    std::vector<Said> m_choices;
    // How many of the line's bytes show, and the part of a letter that time has paid for.
    std::size_t m_shown = 0;
    float m_owed = 0.0f;
};

} // namespace dream::runtime
