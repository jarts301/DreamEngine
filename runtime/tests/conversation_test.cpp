#include "dream/runtime/conversation.h"

#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "dream/runtime/localization.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using dialogue::Value;

namespace {

std::vector<std::byte> bytes(std::string_view text) {
    const auto* const data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

// Stories of lines: "= place" begins one, "? text > place" is a choice, "!name" calls a function,
// "fail" is a mistake, and the rest is said, with its tags after "#".
class FakeDialogue final : public dialogue::Dialogue {
public:
    std::string_view file_extension() const override {
        return "made";
    }
    core::Result<dialogue::StoryHandle> create_story(std::span<const std::byte> file) override {
        std::istringstream text{
            std::string(reinterpret_cast<const char*>(file.data()), file.size())};
        std::vector<std::string> read;
        for (std::string line; std::getline(text, line);) {
            read.push_back(line);
        }
        if (read.empty()) {
            return core::Error{core::ErrorCode::ParseError, "it is empty"};
        }
        lines = std::move(read);
        ++stories;
        at = lines.size();
        return dialogue::StoryHandle{.index = 0, .generation = 1};
    }
    void destroy_story(dialogue::StoryHandle) override {
        --stories;
    }
    void set_function(dialogue::StoryHandle, std::string_view name,
                      dialogue::Function function) override {
        functions[std::string(name)] = std::move(function);
    }
    core::Result<void> start(dialogue::StoryHandle, std::string_view place) override {
        for (std::size_t index = 0; index < lines.size(); ++index) {
            if (lines[index] == "= " + std::string(place)) {
                at = index + 1;
                find_choices();
                return {};
            }
        }
        return core::Error{core::ErrorCode::NotFound, "no such place"};
    }
    core::Result<std::optional<dialogue::Line>> next(dialogue::StoryHandle) override {
        while (says()) {
            const std::string line = lines[at++];
            find_choices();
            if (line == "fail") {
                return core::Error{core::ErrorCode::Unknown, "a mistake"};
            }
            if (line.starts_with("!")) {
                const std::vector<Value> arguments{std::int64_t{2}};
                functions.at(line.substr(1))(arguments);
                continue;
            }
            return std::optional(parse(line));
        }
        return std::optional<dialogue::Line>{};
    }
    bool goes_on(dialogue::StoryHandle) const override {
        return says();
    }
    std::span<const dialogue::Line> choices(dialogue::StoryHandle) const override {
        return offered;
    }
    core::Result<void> choose(dialogue::StoryHandle story, std::size_t index) override {
        return start(story, targets.at(index));
    }
    std::optional<Value> variable(dialogue::StoryHandle, std::string_view name) const override {
        const auto found = variables.find(name);
        return found != variables.end() ? std::optional(found->second) : std::nullopt;
    }
    core::Result<void> set_variable(dialogue::StoryHandle, std::string_view name,
                                    const Value& value) override {
        const auto found = variables.find(name);
        if (found == variables.end()) {
            return core::Error{core::ErrorCode::NotFound, "no such variable"};
        }
        found->second = value;
        return {};
    }
    core::Result<std::vector<std::byte>> save(dialogue::StoryHandle) const override {
        return bytes("saved");
    }
    core::Result<void> load(dialogue::StoryHandle, std::span<const std::byte> saved) override {
        if (saved.size() != 5) {
            return core::Error{core::ErrorCode::ParseError, "it is damaged"};
        }
        return {};
    }

    std::map<std::string, Value, std::less<>> variables{
        {"name", std::string("Ana")}, {"coins", std::int64_t{3}}, {"met", true}, {"far", 1.5}};
    std::map<std::string, dialogue::Function> functions;
    int stories = 0;

private:
    static dialogue::Line parse(const std::string& line) {
        dialogue::Line made;
        std::istringstream parts(line);
        std::getline(parts, made.text, '#');
        for (std::string tag; std::getline(parts, tag, '#');) {
            made.tags.push_back(tag);
        }
        return made;
    }
    bool says() const {
        return at < lines.size() && !lines[at].starts_with("=") && !lines[at].starts_with("?");
    }
    void find_choices() {
        offered.clear();
        targets.clear();
        for (std::size_t index = at; index < lines.size() && lines[index].starts_with("?");
             ++index) {
            const std::size_t arrow = lines[index].find(" > ");
            offered.push_back(parse(lines[index].substr(2, arrow - 2)));
            targets.push_back(lines[index].substr(arrow + 3));
        }
    }

    std::vector<std::string> lines;
    std::size_t at = 0;
    std::vector<dialogue::Line> offered;
    std::vector<std::string> targets;
};

// Lines "key=message".
class FakeFormat final : public localization::CatalogFormat {
public:
    std::string_view file_extension() const override {
        return "txt";
    }
    core::Result<localization::Catalog> parse(std::string_view text) const override {
        localization::Catalog catalog;
        std::istringstream lines{std::string(text)};
        for (std::string line; std::getline(lines, line);) {
            const std::size_t equals = line.find('=');
            catalog.messages[line.substr(0, equals)] = {line.substr(equals + 1)};
        }
        return catalog;
    }
};

struct Fixture {
    FakeState platform;
    core::Config config =
        core::Config::parse("[localization]\nlanguages = [\"en\", \"es\"]").value();
    App app{std::make_unique<FakePlatform>(platform), config};
    Localization text;
    FakeDialogue* module = nullptr;
    Conversation talk;

    explicit Fixture(std::string_view story) {
        platform.assets["localization/en.txt"] = bytes("");
        platform.assets["localization/es.txt"] =
            bytes("who=¿Quién eres, {name}? {coins} {far} {met} {other}\nGuard=Guardia\nyes=Sí");
        platform.assets["dialogue/house.made"] = bytes(story);
        REQUIRE(text.initialize(app, std::make_unique<FakeFormat>()).has_value());
        auto made = std::make_unique<FakeDialogue>();
        module = made.get();
        REQUIRE(talk.initialize(app, &text, std::move(made)).has_value());
        talk.set_options({.letters_per_second = 0.0f});
        REQUIRE(talk.open("assets:/dialogue/house.ink").has_value());
    }
};

constexpr std::string_view k_house = "= guard\n"
                                     "Guard: Who are you?# id: who # voice: guard_1\n"
                                     "A door creaks.\n"
                                     "? Ana# id: yes > name\n"
                                     "? Nobody > nobody\n"
                                     "= name\n"
                                     "!give\n"
                                     "Wait: this, and that: both.# speaker: Guard\n"
                                     "!give\n"
                                     "= nobody\n"
                                     "= broken\n"
                                     "fail\n";

} // namespace

TEST_CASE("A conversation goes line by line, and by what the player chooses") {
    Fixture f(k_house);
    int given = 0;
    f.talk.set_function("give", [&](std::span<const Value> arguments) {
        given += static_cast<int>(std::get<std::int64_t>(arguments[0]));
        return Value{true};
    });
    CHECK_FALSE(f.talk.is_talking());
    REQUIRE(f.talk.start("guard").has_value());
    CHECK(f.talk.is_talking());
    CHECK(f.talk.line().speaker == "Guard");
    CHECK(f.talk.line().text == "Who are you?");
    CHECK(f.talk.line().tag("voice") == "guard_1");
    CHECK_FALSE(f.talk.line().tag("face").has_value());
    CHECK(f.talk.choices().empty());

    f.talk.advance();
    CHECK(f.talk.line().speaker.empty());
    CHECK(f.talk.line().text == "A door creaks.");
    REQUIRE(f.talk.choices().size() == 2);
    CHECK(f.talk.choices()[1].text == "Nobody");
    f.talk.advance();
    CHECK(f.talk.line().text == "A door creaks.");
    CHECK_FALSE(f.talk.choose(2));

    CHECK(f.talk.choose(0));
    CHECK(given == 2);
    // The tag says who speaks, so the text keeps what looks like a name.
    CHECK(f.talk.line().speaker == "Guard");
    CHECK(f.talk.line().text == "Wait: this, and that: both.");
    f.talk.advance();
    CHECK(given == 4);
    CHECK_FALSE(f.talk.is_talking());
}

TEST_CASE("A choice with nothing after it ends the conversation") {
    Fixture f(k_house);
    REQUIRE(f.talk.start("guard").has_value());
    f.talk.advance();
    CHECK(f.talk.choose(1));
    CHECK_FALSE(f.talk.is_talking());
    CHECK(f.talk.line().text.empty());
}

TEST_CASE("Lines and names are in the player's language, with the story's values") {
    Fixture f(k_house);
    REQUIRE(f.text.set_language("es").has_value());
    REQUIRE(f.talk.start("guard").has_value());
    CHECK(f.talk.line().speaker == "Guardia");
    CHECK(f.talk.line().speaker_id == "Guard");
    CHECK(f.talk.line().text == "¿Quién eres, Ana? 3 1.5 true {other}");
    f.talk.advance();
    CHECK(f.talk.choices()[0].text == "Sí");
    CHECK(f.talk.choices()[1].text == "Nobody");
}

TEST_CASE("Letters come with time, whole ones, and choices after them") {
    Fixture f("= a\nñandú\n? Yes > a\n");
    f.talk.set_options({.letters_per_second = 10.0f});
    REQUIRE(f.talk.start("a").has_value());
    CHECK(f.talk.shown().empty());
    f.talk.update(0.1f);
    CHECK(f.talk.shown() == "ñ");
    CHECK(f.talk.choices().empty());
    CHECK_FALSE(f.talk.choose(0));
    f.talk.advance();
    CHECK(f.talk.shown() == "ñandú");
    CHECK(f.talk.choices().size() == 1);
    REQUIRE(f.talk.start("a").has_value());
    f.talk.update(5.0f);
    CHECK(f.talk.is_all_shown());
}

TEST_CASE("A conversation reports what it can't do") {
    Fixture f(k_house);
    CHECK_FALSE(f.talk.start("attic").has_value());
    CHECK_FALSE(f.talk.is_talking());
    REQUIRE(f.talk.start("broken").has_value());
    CHECK_FALSE(f.talk.is_talking());

    f.platform.assets["dialogue/empty.made"] = {};
    CHECK_FALSE(f.talk.open("assets:/dialogue/empty.ink").has_value());
    CHECK_FALSE(f.talk.open("assets:/dialogue/missing.ink").has_value());
    // The one before is still there.
    CHECK(f.talk.start("guard").has_value());
    CHECK(f.module->stories == 1);
    f.talk.close();
    CHECK(f.module->stories == 0);
    CHECK_FALSE(f.talk.start("guard").has_value());
}

TEST_CASE("A story's variables are read, set and saved") {
    Fixture f(k_house);
    CHECK(f.talk.is_set("met"));
    CHECK_FALSE(f.talk.is_set("coins"));
    CHECK(f.talk.set("coins", std::int64_t{5}));
    CHECK(f.talk.get("coins") == Value{std::int64_t{5}});
    CHECK_FALSE(f.talk.set("other", true));

    const auto saved = f.talk.save();
    REQUIRE(saved.has_value());
    REQUIRE(f.talk.start("guard").has_value());
    CHECK_FALSE(f.talk.save().has_value());
    CHECK_FALSE(f.talk.load({}).has_value());
    CHECK(f.talk.is_talking());
    CHECK(f.talk.load(saved.value()).has_value());
    CHECK_FALSE(f.talk.is_talking());
}
