#pragma once

#include <format>
#include <random>
#include <string>
#include <string_view>

namespace dream::core {

// Pieces of the JSON that modules send to services, such as crash reports (ADR 0043) and analytics
// (ADR 0108).

// Text, quoted for JSON.
[[nodiscard]] inline std::string json_string(std::string_view text) {
    std::string quoted = "\"";
    for (const char c : text) {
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
