#include "dream/core/version.h"

#include <doctest/doctest.h>

#include <format>
#include <string>

using dream::core::Version;

TEST_CASE("engine_version_text is the version CMake set, and starts with engine_version") {
    const Version version = dream::core::engine_version();
    const std::string numbers = std::format("{}.{}.{}", version.major_number,
                                            version.minor_number, version.patch_number);
    // As a std::string, which doctest prints on failure; a std::string_view needs <ostream> there.
    const std::string text(dream::core::engine_version_text());

    CHECK(text == DREAM_TEST_EXPECTED_VERSION);
    REQUIRE(text.starts_with(numbers));
    // The numbers alone, or a beta after them.
    const std::string rest = text.substr(numbers.size());
    CHECK((rest.empty() || rest.starts_with("-beta.")));
}

TEST_CASE("versions order by major, then minor, then patch") {
    constexpr Version base{.major_number = 1, .minor_number = 2, .patch_number = 3};

    CHECK(base < Version{.major_number = 2});
    CHECK(base < Version{.major_number = 1, .minor_number = 3});
    CHECK(base < Version{.major_number = 1, .minor_number = 2, .patch_number = 4});
    CHECK(base == Version{.major_number = 1, .minor_number = 2, .patch_number = 3});
}

TEST_CASE("compare_versions orders versions written as text") {
    using dream::core::compare_versions;
    CHECK(compare_versions("1.4.2", "1.4.2") == 0);
    CHECK(compare_versions("1.4", "1.4.0") == 0);
    CHECK(compare_versions("1.9", "1.10") < 0);
    CHECK(compare_versions("2.0", "1.99.99") > 0);
    CHECK(compare_versions("1.02", "1.2") == 0);
    CHECK(compare_versions("1.0.0-beta.2", "1.0.0") < 0);
    CHECK(compare_versions("1.0.0-beta.10", "1.0.0-beta.2") > 0);
    CHECK(compare_versions("1.0.0", "1.0.0-rc.1") > 0);
    CHECK(compare_versions("", "0") == 0);
    CHECK(compare_versions("1.a", "1.b") < 0);
    CHECK(compare_versions("99999999999999999999.1", "100000000000000000000") < 0);
}
