#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/dialogue/dialogue.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_dialogue_ink(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::dialogue;

std::vector<std::byte> read_story(const std::string& name) {
    std::ifstream file(std::string(DREAM_TEST_STORIES "/") + name + ".inkb", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    const auto* const data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

// The line's text without the spaces around it.
std::string trimmed(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \n");
    return first == std::string::npos ? std::string()
                                      : text.substr(first, text.find_last_not_of(" \n") - first + 1);
}

struct Fixture {
    std::unique_ptr<Dialogue> module;
    StoryHandle story;
    std::vector<std::vector<Value>> given;
    bool night = false;

    explicit Fixture(const std::string& name = "house") {
        core::ModuleRegistry registry;
        REQUIRE(modules::register_dialogue_ink(registry).has_value());
        const std::vector<std::string> preference{"ink"};
        auto created = registry.create<Dialogue>(preference, core::Config::parse("").value());
        REQUIRE(created.has_value());
        module = std::move(created.value().instance);
        story = open(name);
    }
    StoryHandle open(const std::string& name) {
        auto made = module->create_story(read_story(name));
        REQUIRE(made.has_value());
        module->set_function(made.value(), "give", [this](std::span<const Value> arguments) {
            given.emplace_back(arguments.begin(), arguments.end());
            return Value{std::string()};
        });
        module->set_function(made.value(), "is_night",
                             [this](std::span<const Value>) { return Value{night}; });
        return made.value();
    }
    // Every line until the player has to choose or it is over, with "!" where it fails.
    std::vector<std::string> say() {
        std::vector<std::string> lines;
        do {
            auto line = module->next(story);
            if (!line.has_value()) {
                lines.push_back("!");
                break;
            }
            if (line.value().has_value()) {
                lines.push_back(trimmed(line.value()->text));
                tags.insert(tags.end(), line.value()->tags.begin(), line.value()->tags.end());
            }
        } while (module->goes_on(story));
        return lines;
    }
    std::vector<std::string> start(const std::string& place) {
        REQUIRE(module->start(story, place).has_value());
        return say();
    }
    std::vector<std::string> choose(std::size_t index) {
        REQUIRE(module->choose(story, index).has_value());
        return say();
    }
    std::vector<std::string> choices() const {
        std::vector<std::string> texts;
        for (const Line& choice : module->choices(story)) {
            texts.push_back(trimmed(choice.text));
        }
        return texts;
    }
    std::vector<std::string> tags;
};

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("A story is said line by line, with its tags, choices and variables") {
    Fixture f;
    CHECK(f.module->file_extension() == "inkb");
    CHECK(f.start("guard") ==
          Texts{"First time.", "Guard: line a.", "Name one, trust 1, ñandú ✓."});
    CHECK(f.tags == Texts{"id: a", "voice: a_1"});
    CHECK(f.choices() == Texts{"Ask", "Take", "Leave"});
    CHECK(f.module->choices(f.story)[0].tags == Texts{"id: ask"});
    CHECK(f.module->variable(f.story, "met") == Value{true});
    CHECK(f.module->variable(f.story, "bag") == Value{std::string("coin")});
    CHECK_FALSE(f.module->variable(f.story, "nothing").has_value());

    // A choice that is taken once is gone.
    CHECK(f.choose(0) == Texts{"You ask.", "Answer.", "Name one, trust 1, ñandú ✓."});
    CHECK(f.choices() == Texts{"Take", "Leave"});

    CHECK(f.choose(0) == Texts{"Take, and go on.", "Taken: coin, key.", "Glued together.",
                               "Name one, trust 2, ñandú ✓."});
    REQUIRE(f.given.size() == 1);
    CHECK(f.given[0] == std::vector<Value>{std::string("key"), std::int64_t{2}});
    CHECK(f.choose(1).empty());
    CHECK(f.choices().empty());

    // The story remembers that it was told.
    CHECK(f.start("guard")[0] == "Second time.");
}

TEST_CASE("The game's answers and values change what is said") {
    Fixture f;
    CHECK(f.start("night") == Texts{"Light."});
    f.night = true;
    CHECK(f.start("night") == Texts{"Dark."});

    CHECK(f.module->set_variable(f.story, "name", std::string("two")).has_value());
    CHECK(f.module->set_variable(f.story, "trust", std::int64_t{6}).has_value());
    CHECK(f.module->set_variable(f.story, "share", std::int64_t{2}).has_value());
    CHECK(f.module->variable(f.story, "share") == Value{2.0});
    CHECK(f.start("guard").back() == "Name two, trust 6, ñandú ✓.");
    CHECK(f.choices().size() == 4);

    CHECK_FALSE(f.module->set_variable(f.story, "trust", std::string("much")).has_value());
    CHECK_FALSE(f.module->set_variable(f.story, "trust", std::int64_t{1} << 40).has_value());
    CHECK_FALSE(f.module->set_variable(f.story, "nothing", true).has_value());
    CHECK(f.module->variable(f.story, "trust") == Value{std::int64_t{6}});
}

TEST_CASE("A place without a line still does what it says") {
    Fixture f;
    CHECK(f.start("silent").empty());
    CHECK(f.module->variable(f.story, "trust") == Value{std::int64_t{9}});
}

TEST_CASE("Mistakes are reported, and the story goes on elsewhere") {
    Fixture f;
    const auto missing = f.module->start(f.story, "attic");
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == core::ErrorCode::NotFound);

    // It asks for what the game doesn't have, and then is as it was before that conversation.
    CHECK(f.module->set_variable(f.story, "name", std::string("two")).has_value());
    CHECK(f.start("broken").back() == "!");
    CHECK(f.module->variable(f.story, "trust") == Value{std::int64_t{1}});
    CHECK_FALSE(f.module->goes_on(f.story));
    CHECK(f.start("guard") == Texts{"First time.", "Guard: line a.", "Name two, trust 1, ñandú ✓."});
    CHECK_FALSE(f.module->choose(f.story, 9).has_value());

    f.module->destroy_story(f.story);
    CHECK_FALSE(f.module->start(f.story, "guard").has_value());
}

TEST_CASE("A file that isn't whole isn't a story") {
    Fixture f;
    std::vector<std::byte> file = read_story("house");
    REQUIRE(file.size() > 200);
    CHECK_FALSE(f.module->create_story({}).has_value());
    for (const std::size_t size : {std::size_t{4}, std::size_t{60}, file.size() / 2}) {
        CHECK_FALSE(f.module->create_story(std::span(file).first(size)).has_value());
    }
    file[0] = std::byte{1};
    CHECK_FALSE(f.module->create_story(file).has_value());
}

TEST_CASE("What was said and the variables are saved") {
    Fixture f;
    (void)f.start("guard");
    (void)f.choose(1);
    (void)f.choose(2);
    (void)f.module->set_variable(f.story, "name", std::string("three"));
    (void)f.start("loop");
    const auto saved = f.module->save(f.story);
    REQUIRE(saved.has_value());
    CHECK(f.start("loop") == Texts{"two"});

    SUBCASE("for the same story") {
        Fixture later;
        REQUIRE(later.module->load(later.story, saved.value()).has_value());
        CHECK(later.module->variable(later.story, "bag") == Value{std::string("coin, key")});
        CHECK(later.start("loop") == Texts{"two"});
        CHECK(later.start("guard") ==
              Texts{"Second time.", "Guard: line b.", "Name three, trust 2, ñandú ✓."});
    }
    SUBCASE("for one that has grown since") {
        Fixture later("house_later");
        REQUIRE(later.module->load(later.story, saved.value()).has_value());
        CHECK(later.start("fresh") == Texts{"Fresh 2 1 7."});
        CHECK(later.start("guard") ==
              Texts{"Second time.", "Guard: line b.", "Changed, trust 2, ñandú ✓."});
    }
    SUBCASE("and damage is noticed") {
        std::vector<std::byte> damaged = saved.value();
        damaged[damaged.size() / 2] ^= std::byte{1};
        CHECK_FALSE(f.module->load(f.story, damaged).has_value());
        CHECK_FALSE(f.module->load(f.story, std::span(damaged).first(10)).has_value());
        CHECK_FALSE(f.module->load(f.story, {}).has_value());
        CHECK(f.module->variable(f.story, "met") == Value{true});
    }
}
