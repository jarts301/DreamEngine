// Stories written in Ink, inkle's language for them, which the build compiles (ADR 0196). inkcpp
// runs them.

#include "dream/core/handle.h"
#include "dream/core/module_registry.h"
#include "dream/dialogue/dialogue.h"
#include "ink_story.h"

#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace dialogue;
using core::Error;
using core::ErrorCode;
using ink_dialogue::InkStory;
using ink_dialogue::Problem;

Error failure(const Problem& problem) {
    return Error{ErrorCode::InvalidArgument, *problem};
}

class InkDialogue final : public Dialogue {
public:
    [[nodiscard]] std::string_view file_extension() const override {
        return "inkb";
    }

    [[nodiscard]] core::Result<StoryHandle>
    create_story(std::span<const std::byte> file) override {
        auto story = std::make_unique<InkStory>();
        if (const Problem problem = story->open(file)) {
            return Error{ErrorCode::ParseError, *problem};
        }
        return retag<StoryTag>(m_stories.create(Story{.ink = std::move(story), .choices = {}}));
    }
    void destroy_story(StoryHandle story) override {
        m_stories.destroy(retag<Story>(story));
    }

    void set_function(StoryHandle handle, std::string_view name, Function function) override {
        if (Story* const story = find(handle)) {
            story->ink->set_function(name, std::move(function));
        }
    }

    [[nodiscard]] core::Result<void> start(StoryHandle handle, std::string_view place) override {
        Story* const story = find(handle);
        if (story == nullptr) {
            return no_story();
        }
        story->choices.clear();
        bool found = false;
        if (const Problem problem = story->ink->start(std::string(place), found)) {
            return failure(problem);
        }
        if (!found) {
            return Error{ErrorCode::NotFound, std::format("the story has no '{}'", place)};
        }
        return {};
    }

    [[nodiscard]] core::Result<std::optional<Line>> next(StoryHandle handle) override {
        Story* const story = find(handle);
        if (story == nullptr) {
            return no_story();
        }
        std::optional<ink_dialogue::Line> read;
        const Problem problem = story->ink->next(read);
        story->choices.clear();
        if (problem) {
            return failure(problem);
        }
        for (const ink_dialogue::Line& choice : story->ink->choices()) {
            story->choices.push_back({.text = choice.text, .tags = choice.tags});
        }
        if (!read.has_value()) {
            return std::optional<Line>{};
        }
        return std::optional(Line{.text = std::move(read->text), .tags = std::move(read->tags)});
    }

    [[nodiscard]] bool goes_on(StoryHandle handle) const override {
        const Story* const story = find(handle);
        return story != nullptr && story->ink->goes_on();
    }

    [[nodiscard]] std::span<const Line> choices(StoryHandle handle) const override {
        const Story* const story = find(handle);
        return story != nullptr ? std::span<const Line>(story->choices) : std::span<const Line>();
    }

    [[nodiscard]] core::Result<void> choose(StoryHandle handle, std::size_t index) override {
        Story* const story = find(handle);
        if (story == nullptr) {
            return no_story();
        }
        if (index >= story->choices.size()) {
            return Error{ErrorCode::InvalidArgument, "there is no such choice"};
        }
        story->choices.clear();
        if (const Problem problem = story->ink->choose(index)) {
            return failure(problem);
        }
        return {};
    }

    [[nodiscard]] std::optional<Value> variable(StoryHandle handle,
                                                std::string_view name) const override {
        const Story* const story = find(handle);
        return story != nullptr ? story->ink->variable(std::string(name)) : std::nullopt;
    }

    [[nodiscard]] core::Result<void> set_variable(StoryHandle handle, std::string_view name,
                                                  const Value& value) override {
        Story* const story = find(handle);
        if (story == nullptr) {
            return no_story();
        }
        if (const Problem problem = story->ink->set_variable(std::string(name), value)) {
            return failure(problem);
        }
        return {};
    }

    [[nodiscard]] core::Result<std::vector<std::byte>> save(StoryHandle handle) const override {
        const Story* const story = find(handle);
        if (story == nullptr) {
            return no_story();
        }
        std::vector<std::byte> saved;
        if (const Problem problem = story->ink->save(saved)) {
            return failure(problem);
        }
        return saved;
    }

    [[nodiscard]] core::Result<void> load(StoryHandle handle,
                                          std::span<const std::byte> saved) override {
        Story* const story = find(handle);
        if (story == nullptr) {
            return no_story();
        }
        if (const Problem problem = story->ink->load(saved)) {
            return failure(problem);
        }
        story->choices.clear();
        return {};
    }

private:
    struct Story {
        std::unique_ptr<InkStory> ink;
        std::vector<Line> choices;
    };

    template <typename To, typename From>
    static core::Handle<To> retag(core::Handle<From> handle) {
        return {.index = handle.index, .generation = handle.generation};
    }
    static Error no_story() {
        return Error{ErrorCode::InvalidArgument, "the story doesn't exist"};
    }
    Story* find(StoryHandle handle) {
        return m_stories.get(retag<Story>(handle));
    }
    const Story* find(StoryHandle handle) const {
        return m_stories.get(retag<Story>(handle));
    }

    core::HandlePool<Story> m_stories;
};

core::Result<std::unique_ptr<Dialogue>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Dialogue>{std::make_unique<InkDialogue>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_dialogue_ink(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Dialogue>{.name = "ink", .create = &create});
}

} // namespace dream::modules
