#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "dream/runtime/localization.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

// Lines "key=form|form", with English's plural rule unless a line "rule=french" asks for one form
// for 0 and 1.
class FakeFormat final : public localization::CatalogFormat {
public:
    std::string_view file_extension() const override {
        return "txt";
    }
    core::Result<localization::Catalog> parse(std::string_view text) const override {
        localization::Catalog catalog;
        catalog.plural_form = [](std::uint64_t count) -> std::size_t { return count != 1 ? 1 : 0; };
        while (!text.empty()) {
            const std::size_t end = std::min(text.find('\n'), text.size());
            const std::string_view line = text.substr(0, end);
            text.remove_prefix(std::min(end + 1, text.size()));
            const std::size_t equals = line.find('=');
            if (equals == std::string_view::npos) {
                return core::Error{core::ErrorCode::ParseError, "No '='"};
            }
            const std::string key(line.substr(0, equals));
            std::string_view forms = line.substr(equals + 1);
            if (key == "rule") {
                catalog.plural_form = [](std::uint64_t count) -> std::size_t {
                    return count > 1 ? 1 : 0;
                };
                continue;
            }
            std::vector<std::string>& message = catalog.messages[key];
            while (true) {
                const std::size_t bar = forms.find('|');
                message.emplace_back(forms.substr(0, bar));
                if (bar == std::string_view::npos) {
                    break;
                }
                forms.remove_prefix(bar + 1);
            }
        }
        return catalog;
    }
};

std::vector<std::byte> bytes(std::string_view text) {
    const auto* const data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

constexpr std::string_view k_config = R"(
[localization]
languages = ["en", "fr", "pt-BR"]
folder = "assets:/text"

[localization.fonts]
fr = "assets:/fonts/french.ttf"
)";

struct Run {
    FakeState state;
    // The App keeps a reference to its config, so it lives here.
    core::Config config;
    std::unique_ptr<App> app;

    explicit Run(std::vector<std::string> preferred = {}, std::string_view text = k_config)
        : config(core::Config::parse(text).value()) {
        state.preferred_languages = std::move(preferred);
        state.assets["text/en.txt"] =
            bytes("menu.start=Start\ncoins={n} coin|{n} coins\ngreeting=Hello, {name}!\n"
                  "only.english=English only");
        state.assets["text/fr.txt"] =
            bytes("rule=french\nmenu.start=Commencer\ncoins={n} pièce|{n} pièces\n"
                  "greeting=Bonjour, {name} !");
        state.assets["text/pt-BR.txt"] = bytes("menu.start=Começar");
        app = std::make_unique<App>(std::make_unique<FakePlatform>(state), config);
    }
};

} // namespace

TEST_CASE("Localization picks the language the system prefers, if the game has it") {
    const std::vector<std::string> languages{"en", "fr", "pt-BR", "es"};
    CHECK(Localization::choose(languages, std::vector<std::string>{"fr-CA", "en"}, "en") == "fr");
    CHECK(Localization::choose(languages, std::vector<std::string>{"pt_br"}, "en") == "pt-BR");
    CHECK(Localization::choose(languages, std::vector<std::string>{"pt-PT"}, "en") == "pt-BR");
    CHECK(Localization::choose(languages, std::vector<std::string>{"de", "es-MX"}, "en") == "es");
    CHECK(Localization::choose(languages, std::vector<std::string>{"ja"}, "en") == "en");
    CHECK(Localization::choose(languages, {}, "en") == "en");
}

TEST_CASE("Localization shows the system's language, falling back to the default's text") {
    Run run({"fr-FR"});
    Localization text;
    REQUIRE(text.initialize(*run.app, std::make_unique<FakeFormat>()).has_value());
    CHECK(text.language() == "fr");
    CHECK(text.text("menu.start") == "Commencer");
    CHECK(text.text("only.english") == "English only");
    CHECK(text.text("missing.key") == "missing.key");
    REQUIRE(text.font().has_value());
    CHECK(*text.font() == "assets:/fonts/french.ttf");
}

TEST_CASE("Localization fills in placeholders and chooses plural forms by the language's rule") {
    Run run;
    Localization text;
    REQUIRE(text.initialize(*run.app, std::make_unique<FakeFormat>()).has_value());
    CHECK(text.language() == "en");
    CHECK(text.text("greeting", {{"name", "Ana"}}) == "Hello, Ana!");
    CHECK(text.plural("coins", 1) == "1 coin");
    CHECK(text.plural("coins", 0) == "0 coins");
    CHECK_FALSE(text.font().has_value());

    REQUIRE(text.set_language("fr").has_value());
    CHECK(text.plural("coins", 0) == "0 pièce");
    CHECK(text.plural("coins", 2) == "2 pièces");
    CHECK(text.text("greeting", {{"name", "Ana"}}) == "Bonjour, Ana !");
    CHECK(text.plural("missing", 3) == "missing 3");
}

TEST_CASE("Localization leaves unknown placeholders, and reads doubled braces as braces") {
    Run run;
    Localization text;
    REQUIRE(text.initialize(*run.app, std::make_unique<FakeFormat>()).has_value());
    CHECK(text.text("greeting") == "Hello, {name}!");
    run.state.assets["text/fr.txt"] = bytes("braces={{literal}} {name} {{{name}}}");
    REQUIRE(text.set_language("fr").has_value());
    CHECK(text.text("braces", {{"name", "x"}}) == "{literal} x {x}");
}

TEST_CASE("Localization refuses languages the project doesn't list, and keeps the one it had") {
    Run run;
    Localization text;
    REQUIRE(text.initialize(*run.app, std::make_unique<FakeFormat>()).has_value());
    CHECK_FALSE(text.set_language("de").has_value());
    run.state.assets.erase("text/pt-BR.txt");
    CHECK_FALSE(text.set_language("pt-BR").has_value());
    CHECK(text.language() == "en");
    CHECK(text.text("menu.start") == "Start");
}

TEST_CASE("Localization reports a default language it can't read, or that isn't listed") {
    Run missing({}, "[localization]\nlanguages = [\"de\"]");
    Localization text;
    CHECK_FALSE(text.initialize(*missing.app, std::make_unique<FakeFormat>()).has_value());

    Run unlisted({}, "[localization]\nlanguages = [\"en\"]\ndefault = \"fr\"");
    CHECK_FALSE(text.initialize(*unlisted.app, std::make_unique<FakeFormat>()).has_value());
}

TEST_CASE("Localization without a module shows keys as themselves") {
    Run run({"fr"});
    Localization text;
    REQUIRE(text.initialize(*run.app).has_value());
    CHECK(text.language().empty());
    CHECK(text.text("menu.start") == "menu.start");
    CHECK(text.plural("coins", 2) == "coins 2");
    CHECK_FALSE(text.set_language("fr").has_value());
}

TEST_CASE("Localization knows the languages written right to left") {
    for (const std::string_view language : {"ar", "ar-EG", "he", "iw", "fa_IR", "UR", "az-Arab"}) {
        CAPTURE(language);
        CHECK(Localization::is_right_to_left(language));
    }
    for (const std::string_view language : {"", "en", "es-419", "ur-Latn-PK", "zh-Hant", "ja"}) {
        CAPTURE(language);
        CHECK_FALSE(Localization::is_right_to_left(language));
    }
}
