#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/localization/localization.h"

#include <doctest/doctest.h>

#include <format>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_localization_po(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::localization;

namespace {

core::Result<Catalog> parse(std::string_view text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_localization_po(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<CatalogFormat>(std::vector<std::string>{"po"}, config);
    REQUIRE(created.has_value());
    CHECK(created.value().instance->file_extension() == "po");
    return created.value().instance->parse(text);
}

std::string message(const Catalog& catalog, std::string_view key, std::size_t form = 0) {
    const auto found = catalog.messages.find(key);
    REQUIRE(found != catalog.messages.end());
    REQUIRE(form < found->second.size());
    return found->second[form];
}

constexpr std::string_view k_polish = R"(# Polish, as a translators' tool writes it.
msgid ""
msgstr ""
"Language: pl\n"
"Plural-Forms: nplurals=3; plural=(n==1 ? 0 : n%10>=2 && n%10<=4 && "
"(n%100<10 || n%100>=20) ? 1 : 2);\n"

#. The title screen's first button.
#: src/menu.cpp:12
msgid "menu.start"
msgstr "Zacznij"

msgid "coins"
msgid_plural "coins"
msgstr[0] "{n} moneta"
msgstr[1] "{n} monety"
msgstr[2] "{n} monet"

msgid "greeting"
msgstr ""
"Witaj, \"{name}\"!\n"
"\tMiłej gry."
)";

} // namespace

TEST_CASE("po files give each key its translation, joining continued lines and undoing escapes") {
    const core::Result<Catalog> catalog = parse(k_polish);
    REQUIRE(catalog.has_value());
    CHECK(catalog.value().messages.size() == 3);
    CHECK(message(catalog.value(), "menu.start") == "Zacznij");
    CHECK(message(catalog.value(), "greeting") == "Witaj, \"{name}\"!\n\tMiłej gry.");
    CHECK(message(catalog.value(), "coins", 2) == "{n} monet");
}

TEST_CASE("po files' plural rules choose each count's form") {
    const core::Result<Catalog> catalog = parse(k_polish);
    REQUIRE(catalog.has_value());
    const auto& form = catalog.value().plural_form;
    CHECK(form(1) == 0);
    CHECK(form(2) == 1);
    CHECK(form(4) == 1);
    CHECK(form(5) == 2);
    CHECK(form(12) == 2);
    CHECK(form(22) == 1);
    CHECK(form(0) == 2);
    CHECK(form(112) == 2);
}

TEST_CASE("po files without a plural rule use English's") {
    const core::Result<Catalog> catalog = parse("msgid \"a\"\nmsgstr \"b\"\n");
    REQUIRE(catalog.has_value());
    CHECK(catalog.value().plural_form(1) == 0);
    CHECK(catalog.value().plural_form(0) == 1);
    CHECK(catalog.value().plural_form(7) == 1);
}

TEST_CASE("po files' plural rules read the operators gettext's rules use") {
    const auto rule = [](std::string_view expression) {
        const core::Result<Catalog> catalog = parse(std::format(
            "msgid \"\"\nmsgstr \"Plural-Forms: nplurals=6; plural={};\\n\"\n", expression));
        REQUIRE(catalog.has_value());
        return catalog.value().plural_form;
    };
    // French: one for 0 and 1.
    CHECK(rule("(n > 1)")(0) == 0);
    CHECK(rule("(n > 1)")(2) == 1);
    // Japanese: one form.
    CHECK(rule("0")(5) == 0);
    // Arabic: six forms.
    const auto arabic = rule("(n==0 ? 0 : n==1 ? 1 : n==2 ? 2 : n%100>=3 && n%100<=10 ? 3 : "
                             "n%100>=11 ? 4 : 5)");
    CHECK(arabic(0) == 0);
    CHECK(arabic(2) == 2);
    CHECK(arabic(5) == 3);
    CHECK(arabic(50) == 4);
    CHECK(arabic(100) == 5);
    // Unary not, and arithmetic.
    CHECK(rule("!(n != 1)")(1) == 1);
    CHECK(rule("n*2-n/2+1 >= 4")(2) == 1);
}

TEST_CASE("po files leave out fuzzy, empty, partial and context entries") {
    const core::Result<Catalog> catalog = parse(R"(
#, fuzzy
msgid "guessed"
msgstr "Adivinado"

msgid "untranslated"
msgstr ""

msgid "half"
msgid_plural "halves"
msgstr[0] "Mitad"
msgstr[1] ""

msgctxt "verb"
msgid "open"
msgstr "Abrir"

#, c-format
msgid "kept"
msgstr "Guardado"
)");
    REQUIRE(catalog.has_value());
    REQUIRE(catalog.value().messages.size() == 1);
    CHECK(message(catalog.value(), "kept") == "Guardado");
}

TEST_CASE("po files report lines they can't read") {
    for (const std::string_view broken : {
             "msgid \"a\"\nmsgstr b\n",
             "msgid \"a\"\nmsgstr \"unterminated\n",
             "\"continues nothing\"\n",
             "msgstr \"no id\"\n",
             "msgid \"a\"\nmsgstr[x] \"b\"\n",
             "msgid \"a\"\nmsgstr \"\\q\"\n",
             "msgid \"a\"\nmsgcomment \"b\"\n",
             "msgid \"\"\nmsgstr \"Plural-Forms: nplurals=2; plural=n !;\\n\"\n",
             "msgid \"\"\nmsgstr \"Plural-Forms: nplurals=2; plural=(n;\\n\"\n",
         }) {
        CAPTURE(broken);
        CHECK_FALSE(parse(broken).has_value());
    }
    // Brackets without end, which would go too deep to read.
    const std::string deep(200'000, '(');
    CHECK_FALSE(
        parse(
            std::format("msgid \"\"\nmsgstr \"Plural-Forms: nplurals=2; plural={}n;\\n\"\n", deep))
            .has_value());
}
