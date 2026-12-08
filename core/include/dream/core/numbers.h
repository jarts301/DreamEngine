#pragma once

#include <charconv>

namespace dream::core {

// Reads a floating-point number from [first, last), as std::from_chars does: no leading spaces or
// plus sign, always a period for decimals whatever the locale, and `value` left as it was when no
// number is there. Use these instead of std::from_chars for floats, which Apple's C++ library has
// only from macOS 26 and iOS 26 on. Every platform reads numbers the same way through them.
std::from_chars_result parse_number(const char* first, const char* last, float& value) noexcept;
std::from_chars_result parse_number(const char* first, const char* last, double& value) noexcept;

} // namespace dream::core
