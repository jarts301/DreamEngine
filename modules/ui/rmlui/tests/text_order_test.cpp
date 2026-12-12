#include "text_order.h"

#include <doctest/doctest.h>

#include <ostream> // Needed for doctest to print std::string.
#include <string>

using namespace dream::modules;

namespace {

std::string text(const char8_t* characters) {
    return reinterpret_cast<const char*>(characters);
}

std::string shown(const char8_t* line, TextDirection direction = TextDirection::Auto) {
    return display_order(text(line), direction);
}

} // namespace

TEST_CASE("Only lines that can look different from how they are stored are ordered") {
    CHECK_FALSE(needs_display_order("", TextDirection::RightToLeft));
    CHECK_FALSE(needs_display_order("Hello!", TextDirection::Auto));
    CHECK_FALSE(needs_display_order(text(u8"Łódź, Привет"), TextDirection::LeftToRight));
    CHECK(needs_display_order(text(u8"שלום"), TextDirection::Auto));
    CHECK(needs_display_order("Hello!", TextDirection::RightToLeft));
}

TEST_CASE("Text written left to right keeps its order") {
    CHECK(shown(u8"Hello (1)!") == "Hello (1)!");
    CHECK(shown(u8"スタート 😀") == text(u8"スタート 😀"));
    CHECK(shown(u8"") == "");
}

TEST_CASE("Hebrew runs right to left, with numbers and other words left to right in it") {
    CHECK(shown(u8"אבג") == text(u8"גבא"));
    CHECK(shown(u8"Go אב now") == text(u8"Go בא now"));
    CHECK(shown(u8"אב 12% OK") == text(u8"OK 12% בא"));
    // Brackets face the other way, so they still open before what they hold.
    CHECK(shown(u8"א (ב)") == text(u8"(ב) א"));
}

TEST_CASE("A line's direction places what has none of its own") {
    CHECK(shown(u8"Hello!", TextDirection::RightToLeft) == "!Hello");
    CHECK(shown(u8"אב!", TextDirection::LeftToRight) == text(u8"בא!"));
    CHECK(shown(u8"אב!", TextDirection::Auto) == text(u8"!בא"));
}

TEST_CASE("Arabic letters join their neighbors") {
    // Beh takes each of its four shapes; dal doesn't join what follows it.
    CHECK(shown(u8"ب") == text(u8"ﺏ"));
    CHECK(shown(u8"ببب") == text(u8"ﺐﺒﺑ"));
    CHECK(shown(u8"دب") == text(u8"ﺏﺩ"));
    CHECK(shown(u8"ب ب") == text(u8"ﺏ ﺏ"));
    // "Salam": lam and alef are one shape.
    CHECK(shown(u8"سلام") == text(u8"ﻡﻼﺳ"));
    CHECK(shown(u8"لا") == text(u8"ﻻ"));
    // Urdu's and Persian's own letters, and a joiner that keeps two letters apart.
    CHECK(shown(u8"پے") == text(u8"ﮯﭘ"));
    CHECK(shown(u8"می‌شد") == text(u8"ﺪﺷﯽﻣ"));
}

TEST_CASE("Marks stay after their letter and don't part joined ones") {
    CHECK(shown(u8"בּא") == text(u8"אבּ"));
    CHECK(shown(u8"بَب") == text(u8"ﺐﺑَ"));
    CHECK(shown(u8"لَا") == text(u8"ﻻَ"));
}

TEST_CASE("Characters that only direct the order aren't shown") {
    CHECK(shown(u8"a‎‫b‬") == "ab");
}
