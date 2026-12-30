#pragma once

#include <cstddef>
#include <string_view>

namespace dream::core {

// All of the engine's text is UTF-8, where a character takes 1 to 4 bytes. What comes from
// elsewhere, or was cut to fit, may not be.

// How many bytes the character at the start of `text` takes, or 0 when they aren't one: cut short,
// written longer than needed, half of a pair, or past the last character there is.
[[nodiscard]] constexpr std::size_t utf8_length(std::string_view text) noexcept {
    if (text.empty()) {
        return 0;
    }
    const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(text[at]); };
    const unsigned lead = byte(0);
    if (lead < 0x80) {
        return 1;
    }
    const std::size_t length = lead < 0xC2   ? 0
                               : lead < 0xE0 ? 2
                               : lead < 0xF0 ? 3
                               : lead < 0xF5 ? 4
                                             : 0;
    if (length == 0 || length > text.size()) {
        return 0;
    }
    unsigned code = lead & (0x7FU >> length);
    for (std::size_t at = 1; at < length; ++at) {
        if ((byte(at) & 0xC0U) != 0x80U) {
            return 0;
        }
        code = (code << 6U) | (byte(at) & 0x3FU);
    }
    if ((length == 3 && (code < 0x800 || (code >= 0xD800 && code < 0xE000))) ||
        (length == 4 && (code < 0x10000 || code > 0x10FFFF))) {
        return 0;
    }
    return length;
}

[[nodiscard]] constexpr bool is_utf8(std::string_view text) noexcept {
    while (!text.empty()) {
        const std::size_t length = utf8_length(text);
        if (length == 0) {
            return false;
        }
        text.remove_prefix(length);
    }
    return true;
}

// As much of the start of `text` as fits in `bytes` without cutting a character in two.
[[nodiscard]] constexpr std::string_view utf8_start(std::string_view text,
                                                    std::size_t bytes) noexcept {
    if (text.size() <= bytes) {
        return text;
    }
    // The first byte left out is inside a character when it is one of those that follow a lead.
    const auto follows = [&](std::size_t at) {
        return (static_cast<unsigned char>(text[at]) & 0xC0U) == 0x80U;
    };
    std::size_t end = bytes;
    while (end > 0 && bytes - end < 3 && follows(end)) {
        --end;
    }
    return text.substr(0, follows(end) ? bytes : end);
}

} // namespace dream::core
