#include "dream/core/config.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <format>
#include <ostream> // Needed for doctest to print std::string_view.
#include <string>
#include <string_view>
#include <vector>

using namespace dream::core;
using doctest::Approx;

namespace {

constexpr const char* k_sample = R"(
title = "Dream"
fullscreen = true
width = 1920
scale = 1.5
whole_scale = 2

[modules.windows]
rhi = ["d3d12", "vulkan"]
physics = []
)";

} // namespace

TEST_CASE("Config reads every supported value type") {
    const Result<Config> result = Config::parse(k_sample);
    REQUIRE(result.has_value());
    const Config& config = result.value();

    CHECK(config.get_string("title").value_or("") == "Dream");
    CHECK(config.get_bool("fullscreen").value_or(false));
    CHECK(config.get_int("width").value_or(0) == 1920);
    CHECK(config.get_float("scale").value_or(0.0) == Approx(1.5));
}

TEST_CASE("Config reads integers as floats, but not the reverse") {
    const Result<Config> result = Config::parse(k_sample);
    REQUIRE(result.has_value());

    CHECK(result.value().get_float("whole_scale").value_or(0.0) == Approx(2.0));
    CHECK_FALSE(result.value().get_int("scale").has_value());
}

TEST_CASE("Config uses dotted paths for nested tables") {
    const Result<Config> result = Config::parse(k_sample);
    REQUIRE(result.has_value());

    const auto backends = result.value().get_string_list("modules.windows.rhi");
    REQUIRE(backends.has_value());
    REQUIRE(backends->size() == 2);
    CHECK((*backends)[0] == "d3d12");
    CHECK((*backends)[1] == "vulkan");

    const auto empty = result.value().get_string_list("modules.windows.physics");
    REQUIRE(empty.has_value());
    CHECK(empty->empty());
}

TEST_CASE("Config returns nothing for a missing key or the wrong type") {
    const Result<Config> result = Config::parse(k_sample);
    REQUIRE(result.has_value());
    const Config& config = result.value();

    CHECK_FALSE(config.contains("missing"));
    CHECK_FALSE(config.get_string("missing").has_value());
    CHECK_FALSE(config.get_int("modules.windows").has_value());
    CHECK(config.contains("title"));
    CHECK_FALSE(config.get_int("title").has_value());
    CHECK_FALSE(config.get_string("width").has_value());
}

TEST_CASE("Config lists the values directly inside a table") {
    const Result<Config> result = Config::parse(R"(
[input]
speed = 1

[input.actions]
jump = ["key:space"]
fire = ["mouse:left"]

[input.actions.nested]
ignored = 1

[input_other]
unrelated = 1
)");
    REQUIRE(result.has_value());

    const auto names = result.value().keys_in("input.actions");
    REQUIRE(names.size() == 2);
    CHECK(names[0] == "fire");
    CHECK(names[1] == "jump");

    CHECK(result.value().keys_in("input").size() == 1);
    CHECK(result.value().keys_in("missing").empty());
}

TEST_CASE("Config lists the values outside every table") {
    const Result<Config> result =
        Config::parse("version = 1\nname = \"yard\"\n[input]\nfire = 2\n");
    REQUIRE(result.has_value());
    CHECK(result.value().keys_in("") == std::vector<std::string_view>{"name", "version"});
}

TEST_CASE("Config doesn't take nan for a number") {
    const Result<Config> result = Config::parse("a = nan\nb = [1.0, -nan]\nc = inf\nd = [inf]");
    REQUIRE(result.has_value());
    CHECK_FALSE(result.value().get_float("a").has_value());
    CHECK_FALSE(result.value().get_float_list("b").has_value());
    CHECK(result.value().get_float("c").has_value());
    CHECK(result.value().get_float_list("d").has_value());
}

TEST_CASE("Config reads arrays of numbers") {
    const Result<Config> result = Config::parse(R"(
position = [1, 2.5, -3]
empty = []
names = ["a"]
)");
    REQUIRE(result.has_value());

    const auto position = result.value().get_float_list("position");
    REQUIRE(position.has_value());
    REQUIRE(position->size() == 3);
    CHECK((*position)[0] == Approx(1.0));
    CHECK((*position)[1] == Approx(2.5));
    CHECK((*position)[2] == Approx(-3.0));

    const auto empty = result.value().get_float_list("empty");
    REQUIRE(empty.has_value());
    CHECK(empty->empty());

    CHECK_FALSE(result.value().get_float_list("names").has_value());
    CHECK_FALSE(result.value().get_float_list("missing").has_value());
    CHECK_FALSE(result.value().get_string_list("position").has_value());
}

TEST_CASE("Config lists the tables directly inside a table") {
    const Result<Config> result = Config::parse(R"(
top = 1

[entities.zeta]
value = 1

[entities.alpha.transform]
scale = 1

[entities.alpha.spin]
speed = 1

[entities.empty]

[entities-other.thing]
value = 1
)");
    REQUIRE(result.has_value());
    const Config& config = result.value();

    const auto entities = config.tables_in("entities");
    REQUIRE(entities.size() == 3);
    CHECK(entities[0] == "alpha");
    CHECK(entities[1] == "empty");
    CHECK(entities[2] == "zeta");

    const auto components = config.tables_in("entities.alpha");
    REQUIRE(components.size() == 2);
    CHECK(components[0] == "spin");
    CHECK(components[1] == "transform");

    CHECK(config.tables_in("entities.zeta").empty());
    CHECK(config.tables_in("missing").empty());

    const auto top_level = config.tables_in("");
    REQUIRE(top_level.size() == 2);
    CHECK(top_level[0] == "entities");
    CHECK(top_level[1] == "entities-other");
}

TEST_CASE("Config accepts empty text") {
    CHECK(Config::parse("").has_value());
}

TEST_CASE("Config reports where a syntax error is") {
    const Result<Config> result = Config::parse("valid = 1\nbroken = \n");
    REQUIRE_FALSE(result.has_value());

    CHECK(result.error().code == ErrorCode::ParseError);
    CHECK(result.error().message.find("Line 2") != std::string::npos);
}

TEST_CASE("Config rejects values it cannot represent") {
    const Result<Config> date = Config::parse("when = 2026-11-09");
    REQUIRE_FALSE(date.has_value());
    CHECK(date.error().message.find("when") != std::string::npos);

    const Result<Config> mixed = Config::parse("list = [\"a\", 1]");
    REQUIRE_FALSE(mixed.has_value());
    CHECK(mixed.error().message.find("list") != std::string::npos);
}

TEST_CASE("Config reads a setting given as key=value") {
    const Result<Config> port = Config::parse_setting("duo.port=27016");
    REQUIRE(port.has_value());
    CHECK(port.value().get_int("duo.port") == 27016);

    const Result<Config> on = Config::parse_setting("app.vsync=false");
    REQUIRE(on.has_value());
    CHECK(on.value().get_bool("app.vsync") == false);

    const Result<Config> list = Config::parse_setting("modules.server.net_transport=[\"enet\"]");
    REQUIRE(list.has_value());
    REQUIRE(list.value().get_string_list("modules.server.net_transport").has_value());
    CHECK(list.value().get_string_list("modules.server.net_transport")->front() == "enet");

    // What isn't TOML is text, quotes and all.
    const Result<Config> address = Config::parse_setting("duo.address=127.0.0.1");
    REQUIRE(address.has_value());
    CHECK(address.value().get_string("duo.address") == "127.0.0.1");
    const Result<Config> title = Config::parse_setting("app.title=Bob's \"server\" \\ 2");
    REQUIRE(title.has_value());
    CHECK(title.value().get_string("app.title") == "Bob's \"server\" \\ 2");
    const Result<Config> empty = Config::parse_setting("duo.role=");
    REQUIRE(empty.has_value());
    CHECK(empty.value().get_string("duo.role") == "");
    const Result<Config> date = Config::parse_setting("save.when=2026-11-09");
    REQUIRE(date.has_value());
    CHECK(date.value().get_string("save.when") == "2026-11-09");

    for (const char* const wrong : {"duo.port", "=1", ".port=1", "duo..port=1", "duo port=1",
                                     "C:/games/level.toml"}) {
        CAPTURE(wrong);
        const Result<Config> refused = Config::parse_setting(wrong);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == ErrorCode::InvalidArgument);
    }
}

TEST_CASE("Config puts another config's values over its own") {
    Result<Config> config = Config::parse(R"(
[app]
title = "Duo"
max_fps = 0

[server.app]
max_fps = 60

[server.duo]
role = "server"
)");
    REQUIRE(config.has_value());
    const Config copy = config.value();
    config.value().merge(copy, "server");
    CHECK(config.value().get_string("app.title") == "Duo");
    CHECK(config.value().get_int("app.max_fps") == 60);
    CHECK(config.value().get_string("duo.role") == "server");
    CHECK(config.value().tables_in("").size() == 3);
    CHECK(config.value().keys_in("duo").size() == 1);

    const Result<Config> setting = Config::parse_setting("app.title=Other");
    REQUIRE(setting.has_value());
    config.value().merge(setting.value());
    CHECK(config.value().get_string("app.title") == "Other");
    CHECK(config.value().get_int("app.max_fps") == 60);
}

// Found by fuzz/settings_fuzzer.cpp (ADR 0142).
TEST_CASE("Config refuses tables whose name isn't one") {
    for (const std::string_view text : {"[=]", "[,a]", "[a.=]", "[[=]]", "[\n]", "[", "[[", "[a.",
                                        "a.=1", "a = {=1}", "a = {b=1,=2}",
                                        "a = \xC3\xA9", "a = [1\xC3\xA9]"}) {
        CAPTURE(text);
        const Result<Config> result = Config::parse(text);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ErrorCode::ParseError);
    }
}

// Found by fuzz/settings_fuzzer.cpp (ADR 0142).
TEST_CASE("Config refuses empty names and tables without end") {
    const auto refused = [](const std::string& text) {
        const Result<Config> result = Config::parse(text);
        return !result.has_value() && result.error().code == ErrorCode::ParseError;
    };
    for (const std::string text : {"[\"\"]", "['']", "\"\" = 1", "[a.\"\"]", "a.\"\".b = 1",
                                   "a = {\"\" = 1}"}) {
        CAPTURE(text);
        CHECK(refused(text));
    }

    // `count` names, each inside the one before.
    const auto names = [](std::size_t count) {
        std::string text = "a";
        for (std::size_t index = 1; index < count; ++index) {
            text += ".a";
        }
        return text;
    };
    CHECK(Config::parse(std::format("[{}]\nx = 1", names(16))).has_value());
    for (const std::size_t count : {std::size_t{40}, std::size_t{100000}}) {
        CAPTURE(count);
        CHECK(refused(std::format("[{}]\nx = 1", names(count))));
        CHECK(refused(names(count) + " = 1"));
    }
    // Both ways to nest them at once.
    std::string both = "1";
    for (int index = 0; index < 30; ++index) {
        both = std::format("{{{} = {}}}", names(30), both);
    }
    CHECK(refused("a = " + both));
}

TEST_CASE("Config puts one table inside another, and sets values") {
    const Config from = Config::parse("[a.b]\nx = 1\n[a.b.empty]\n[ab]\ny = 2\n").value();
    Config into = Config::parse("[in.here]\nx = 5\nz = 3\n").value();
    into.merge_into("in.here", from, "a.b");
    CHECK(into.get_int("in.here.x") == 1);
    CHECK(into.get_int("in.here.z") == 3);
    CHECK(into.has_table("in.here.empty"));
    CHECK_FALSE(into.contains("in.here.y"));
    // It exists even when there is nothing to put in it.
    into.merge_into("new.table", from, "none");
    CHECK(into.has_table("new"));
    CHECK(into.has_table("new.table"));

    into.set("far.off.w", std::string("here"));
    CHECK(into.get_string("far.off.w") == "here");
    CHECK(into.has_table("far.off"));
    into.set("far.off.w", true);
    CHECK(into.get_bool("far.off.w") == true);
}
