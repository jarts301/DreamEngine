#include "dream/core/math/fixed.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <limits>

using namespace dream::core;

TEST_CASE("Fixed numbers convert to and from integers, ratios and floats") {
    CHECK(Fixed::from_int(3).raw() == 3 * 65536);
    CHECK(Fixed::from_int(-2).floor() == -2);
    CHECK(Fixed::ratio(3, 2).to_double() == 1.5);
    CHECK(Fixed::ratio(-1, 4).to_double() == -0.25);
    CHECK(Fixed::from_float(0.75).raw() == 49152);
    CHECK(Fixed::from_float(-0.75).raw() == -49152);
    CHECK(Fixed::from_float(1.0 / 3.0).raw() == 21845);
    CHECK(Fixed::ratio(-1, 2).floor() == -1);
}

TEST_CASE("Fixed arithmetic is exact where it can be") {
    const Fixed a = Fixed::ratio(5, 2);
    const Fixed b = Fixed::ratio(1, 4);
    CHECK(a + b == Fixed::ratio(11, 4));
    CHECK(a - b == Fixed::ratio(9, 4));
    CHECK(a * b == Fixed::ratio(5, 8));
    CHECK(a / b == Fixed::from_int(10));
    CHECK(-a == Fixed::ratio(-5, 2));
    CHECK(a * 3 == Fixed::ratio(15, 2));
    CHECK(a / 5 == Fixed::ratio(1, 2));
    CHECK(Fixed::from_int(-3) * Fixed::ratio(1, 2) == Fixed::ratio(-3, 2));
    Fixed c = a;
    c += b;
    c *= Fixed::from_int(2);
    c -= Fixed::from_int(1);
    c /= Fixed::from_int(2);
    CHECK(c == Fixed::ratio(9, 4));
}

TEST_CASE("Fixed numbers compare, and have abs, min, max and clamp") {
    const Fixed one = Fixed::from_int(1);
    const Fixed two = Fixed::from_int(2);
    CHECK(one < two);
    CHECK(two >= one);
    CHECK(abs(-two) == two);
    CHECK(min(one, two) == one);
    CHECK(max(one, two) == two);
    CHECK(clamp(Fixed::from_int(5), one, two) == two);
    CHECK(clamp(Fixed::from_int(-5), one, two) == one);
}

TEST_CASE("Dividing a Fixed number by zero gives the largest or smallest one") {
    CHECK(Fixed::from_int(1) / Fixed{} == Fixed::from_raw(std::numeric_limits<std::int32_t>::max()));
    CHECK(Fixed::from_int(-1) / Fixed{} ==
          Fixed::from_raw(std::numeric_limits<std::int32_t>::min()));
}

TEST_CASE("Fixed square roots round down to a step") {
    CHECK(sqrt(Fixed::from_int(4)) == Fixed::from_int(2));
    CHECK(sqrt(Fixed::ratio(9, 4)) == Fixed::ratio(3, 2));
    CHECK(sqrt(Fixed::from_int(2)).raw() == 92681);
    CHECK(sqrt(Fixed::from_int(30000)).floor() == 173);
    CHECK(sqrt(Fixed::from_int(-1)) == Fixed{});
    CHECK(sqrt(Fixed{}) == Fixed{});
}

TEST_CASE("Fixed vectors add, subtract and scale") {
    const FixedVec2 a{Fixed::from_int(1), Fixed::from_int(2)};
    const FixedVec2 b{Fixed::ratio(1, 2), Fixed::from_int(-1)};
    CHECK(a + b == FixedVec2{Fixed::ratio(3, 2), Fixed::from_int(1)});
    CHECK(a - b == FixedVec2{Fixed::ratio(1, 2), Fixed::from_int(3)});
    CHECK(a * Fixed::from_int(2) == FixedVec2{Fixed::from_int(2), Fixed::from_int(4)});
}

TEST_CASE("The deterministic random numbers are the same everywhere") {
    DeterministicRandom random{1};
    CHECK(random.next() == 270369u);
    CHECK(random.next() == 67634689u);
    DeterministicRandom again{1};
    again.next();
    again.next();
    CHECK(again.state == random.state);
    DeterministicRandom bounded{12345};
    for (int i = 0; i < 1000; ++i) {
        CHECK(bounded.below(6) < 6u);
    }
    CHECK(bounded.below(0) == 0u);
}
