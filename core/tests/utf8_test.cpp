#include "dream/core/json_text.h"
#include "dream/core/utf8.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>

using namespace dream::core;
using namespace std::string_view_literals;

namespace {

// One character of each length: A, n with a tilde, the sign for "sound" and a game controller.
constexpr std::string_view k_one = "A";
constexpr std::string_view k_two = "\xC3\xB1";
constexpr std::string_view k_three = "\xE9\x9F\xB3";
constexpr std::string_view k_four = "\xF0\x9F\x8E\xAE";

} // namespace

TEST_CASE("each character's length is told, up to the last one there is") {
    CHECK(utf8_length(k_one) == 1);
    CHECK(utf8_length(k_two) == 2);
    CHECK(utf8_length(k_three) == 3);
    CHECK(utf8_length(k_four) == 4);
    CHECK(utf8_length("\0"sv) == 1);
    CHECK(utf8_length("\x7F") == 1);
    // U+0080, U+0800, the characters around the halves of pairs, U+10000 and U+10FFFF.
    CHECK(utf8_length("\xC2\x80") == 2);
    CHECK(utf8_length("\xE0\xA0\x80") == 3);
    CHECK(utf8_length("\xED\x9F\xBF") == 3);
    CHECK(utf8_length("\xEE\x80\x80") == 3);
    CHECK(utf8_length("\xF0\x90\x80\x80") == 4);
    CHECK(utf8_length("\xF4\x8F\xBF\xBF") == 4);
}

TEST_CASE("bytes that aren't a character have no length") {
    CHECK(utf8_length("") == 0);
    // Cut short, by the end of the text and by another character.
    CHECK(utf8_length(k_two.substr(0, 1)) == 0);
    CHECK(utf8_length(k_four.substr(0, 3)) == 0);
    CHECK(utf8_length("\xE9\x9F-") == 0);
    // The rest of a character, without its start.
    CHECK(utf8_length("\x9F\xB3") == 0);
    // Longer than needed, such as "/" in 2 and 3 bytes, which has fooled checks of paths.
    CHECK(utf8_length("\xC0\xAF") == 0);
    CHECK(utf8_length("\xE0\x80\xAF") == 0);
    CHECK(utf8_length("\xF0\x82\x82\xAC") == 0);
    // Half of a pair, and past U+10FFFF.
    CHECK(utf8_length("\xED\xA0\x80") == 0);
    CHECK(utf8_length("\xF4\x90\x80\x80") == 0);
    CHECK(utf8_length("\xF5\x80\x80\x80") == 0);
    CHECK(utf8_length("\xFF") == 0);
}

TEST_CASE("text is UTF-8 when all of it is") {
    CHECK(is_utf8(""));
    CHECK(is_utf8("A\xC3\xB1\xE9\x9F\xB3\xF0\x9F\x8E\xAE."));
    CHECK_FALSE(is_utf8("Espa\xF1"
                        "a"));
    CHECK_FALSE(is_utf8("A\xC3"));
}

TEST_CASE("text is cut between characters") {
    CHECK(utf8_start("score", 5) == "score");
    CHECK(utf8_start("score", 3) == "sco");
    CHECK(utf8_start("score", 0).empty());
    for (const std::string_view character : {k_two, k_three, k_four}) {
        const std::string text = "ab" + std::string(character) + "c";
        for (std::size_t bytes = 2; bytes < 2 + character.size(); ++bytes) {
            CAPTURE(bytes);
            CHECK(utf8_start(text, bytes) == "ab");
        }
        CHECK(utf8_start(text, 2 + character.size()) == "ab" + std::string(character));
        CHECK(utf8_start(character, 1).empty());
    }
    // Text that isn't UTF-8 is cut anywhere, and not looked back through for long.
    CHECK(utf8_start("\x80\x80\x80\x80\x80\x80\x80\x80", 6).size() == 6);
}

TEST_CASE("JSON text is quoted") {
    CHECK(json_string("") == "\"\"");
    CHECK(json_string("a \"b\"\\c\n\r\t\x01") == "\"a \\\"b\\\"\\\\c\\n\\r\\t\\u0001\"");
    CHECK(json_string("\0"sv) == "\"\\u0000\"");
    CHECK(json_string("A\xC3\xB1\xE9\x9F\xB3\xF0\x9F\x8E\xAE") ==
          "\"A\xC3\xB1\xE9\x9F\xB3\xF0\x9F\x8E\xAE\"");
}

TEST_CASE("JSON text has a mark for each byte that isn't UTF-8") {
    CHECK(json_string("caf\xE9 \"x\"") == "\"caf\xEF\xBF\xBD \\\"x\\\"\"");
    // A character that was cut, as at the end of a long log line.
    CHECK(json_string("\xE9\x9F") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\"");
    std::string every;
    for (int byte = 0; byte < 256; ++byte) {
        every.push_back(static_cast<char>(byte));
    }
    CHECK(is_utf8(json_string(every)));
}
