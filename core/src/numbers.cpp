#include "dream/core/numbers.h"

#include <fast_float/fast_float.h>

namespace dream::core {

namespace {

template <typename T>
std::from_chars_result parse(const char* first, const char* last, T& value) noexcept {
    const auto result = fast_float::from_chars(first, last, value);
    return std::from_chars_result{result.ptr, result.ec};
}

} // namespace

std::from_chars_result parse_number(const char* first, const char* last, float& value) noexcept {
    return parse(first, last, value);
}

std::from_chars_result parse_number(const char* first, const char* last, double& value) noexcept {
    return parse(first, last, value);
}

} // namespace dream::core
