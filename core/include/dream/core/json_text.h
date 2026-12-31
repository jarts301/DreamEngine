#pragma once

#include "dream/core/utf8.h"

#include <cstddef>
#include <format>
#include <random>
#include <string>
#include <string_view>

namespace dream::core {

// Pieces of the JSON that modules send to services, such as crash reports (ADR 0043) and analytics
// (ADR 0108).

// Text, quoted for JSON. JSON is UTF-8, and a service refuses all of it over one byte that isn't,
// so each such byte becomes U+FFFD, the mark of a character that was lost.
[[nodiscard]] inline std::string json_string(std::string_view text) {
    std::string quoted = "\"";
    while (!text.empty()) {
        const std::size_t length = utf8_length(text);
        if (length != 1) {
            quoted += length == 0 ? std::string_view("\xEF\xBF\xBD") : text.substr(0, length);
            text.remove_prefix(length == 0 ? 1 : length);
            continue;
        }
        const char c = text.front();
        text.remove_prefix(1);
        switch (c) {
        case '"':
            quoted += "\\\"";
            break;
        case '\\':
            quoted += "\\\\";
            break;
        case '\n':
            quoted += "\\n";
            break;
        case '\r':
            quoted += "\\r";
            break;
        case '\t':
            quoted += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                quoted += std::format("\\u{:04x}", static_cast<unsigned>(c));
            } else {
                quoted += c;
            }
        }
    }
    return quoted + "\"";
}

// 32 random hexadecimal digits, which say nothing about the device or its player.
[[nodiscard]] inline std::string random_id() {
    std::random_device device;
    std::string id;
    for (int index = 0; index < 4; ++index) {
        id += std::format("{:08x}", device());
    }
    return id;
}

} // namespace dream::core
