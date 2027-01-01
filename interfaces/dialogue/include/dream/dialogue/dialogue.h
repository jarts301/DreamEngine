#pragma once

#include "dream/core/handle.h"
#include "dream/core/result.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dream::dialogue {

// Runs what people say to each other (ADR 0196): lines, and choices that lead to other lines, which
// a writer keeps in a file with the story's own variables. How it is written is the module's own.
// The runtime's Conversation puts a line in the player's language and says who speaks.

struct StoryTag;
// A file's story, with how far it is: its variables, and what was said. It holds one conversation
// at a time.
using StoryHandle = core::Handle<StoryTag>;

using Value = std::variant<bool, std::int64_t, double, std::string>;

// Something a story asks the game to do or to tell, such as `give("key")`.
using Function = std::function<Value(std::span<const Value> arguments)>;

struct Line {
    std::string text;
    // What the writer notes beside it for the game, such as "voice: guard_1".
    std::vector<std::string> tags;
};

class Dialogue {
public:
    static constexpr std::string_view k_module_interface = "dialogue";

    virtual ~Dialogue() = default;

    // The ending of the files it reads, without the dot, where the build makes them from what the
    // writer wrote. Empty for a module that reads none, as `null`.
    [[nodiscard]] virtual std::string_view file_extension() const = 0;

    // Fails when the file isn't a story.
    [[nodiscard]] virtual core::Result<StoryHandle>
    create_story(std::span<const std::byte> file) = 0;
    virtual void destroy_story(StoryHandle story) = 0;

    // Before the first `start` of a story that calls it. A function must not call this module.
    virtual void set_function(StoryHandle story, std::string_view name, Function function) = 0;

    // Begins the conversation at a place the writer named, leaving the one before. The story's
    // variables stay. NotFound when it has no such place.
    [[nodiscard]] virtual core::Result<void> start(StoryHandle story, std::string_view place) = 0;

    // The next line, or nothing when the player has to choose, or the conversation is over. Fails
    // on a mistake in the story that only shows as it runs, which ends the conversation, with the
    // variables as they were when it began.
    // What the story asks of the game on the way to a line, it asks here.
    [[nodiscard]] virtual core::Result<std::optional<Line>> next(StoryHandle story) = 0;

    // Whether there is more to take with `next`, which may still turn out to be nothing.
    [[nodiscard]] virtual bool goes_on(StoryHandle story) const = 0;

    // What the player can choose, once it doesn't go on: none when the conversation is over. Valid
    // until the next call.
    [[nodiscard]] virtual std::span<const Line> choices(StoryHandle story) const = 0;
    [[nodiscard]] virtual core::Result<void> choose(StoryHandle story, std::size_t index) = 0;

    // The story's own variables. Setting one fails when it has none of that name, or another kind.
    [[nodiscard]] virtual std::optional<Value> variable(StoryHandle story,
                                                        std::string_view name) const = 0;
    [[nodiscard]] virtual core::Result<void> set_variable(StoryHandle story, std::string_view name,
                                                          const Value& value) = 0;

    // Its variables and what was said, for the game's save. Between conversations.
    [[nodiscard]] virtual core::Result<std::vector<std::byte>> save(StoryHandle story) const = 0;
    // Fails, changing nothing, when that is damaged or of a story too different from this one.
    [[nodiscard]] virtual core::Result<void> load(StoryHandle story,
                                                  std::span<const std::byte> saved) = 0;
};

} // namespace dream::dialogue
