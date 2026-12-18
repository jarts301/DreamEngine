#include "dream/core/version.h"

#include <algorithm>
#include <string_view>

namespace dream::core {

Version engine_version() noexcept {
    return Version{
        .major_number = DREAM_VERSION_MAJOR,
        .minor_number = DREAM_VERSION_MINOR,
        .patch_number = DREAM_VERSION_PATCH,
    };
}

std::string_view engine_version_text() noexcept {
    return DREAM_VERSION_TEXT;
}

namespace {

// The next part of `text` before a '.', taken off it.
std::string_view next_part(std::string_view& text) {
    const std::size_t dot = text.find('.');
    const std::string_view part = text.substr(0, dot);
    text = dot == std::string_view::npos ? std::string_view{} : text.substr(dot + 1);
    return part;
}

bool all_digits(std::string_view part) {
    return !part.empty() && std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; });
}

int compare_parts(std::string_view a, std::string_view b) {
    if (all_digits(a) && all_digits(b)) {
        // Numbers as numbers, whatever their leading zeros or length.
        a.remove_prefix(std::min(a.find_first_not_of('0'), a.size()));
        b.remove_prefix(std::min(b.find_first_not_of('0'), b.size()));
        if (a.size() != b.size()) {
            return a.size() < b.size() ? -1 : 1;
        }
    }
    const int order = a.compare(b);
    return order < 0 ? -1 : (order > 0 ? 1 : 0);
}

int compare_dotted(std::string_view a, std::string_view b) {
    while (!a.empty() || !b.empty()) {
        std::string_view left = next_part(a);
        std::string_view right = next_part(b);
        if (left.empty()) {
            left = "0";
        }
        if (right.empty()) {
            right = "0";
        }
        if (const int order = compare_parts(left, right); order != 0) {
            return order;
        }
    }
    return 0;
}

} // namespace

int compare_versions(std::string_view a, std::string_view b) noexcept {
    const std::size_t a_dash = a.find('-');
    const std::size_t b_dash = b.find('-');
    if (const int order = compare_dotted(a.substr(0, a_dash), b.substr(0, b_dash)); order != 0) {
        return order;
    }
    // A prerelease comes before its release.
    if ((a_dash == std::string_view::npos) != (b_dash == std::string_view::npos)) {
        return a_dash == std::string_view::npos ? 1 : -1;
    }
    if (a_dash == std::string_view::npos) {
        return 0;
    }
    return compare_dotted(a.substr(a_dash + 1), b.substr(b_dash + 1));
}

} // namespace dream::core
