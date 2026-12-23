#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace dream::online_services {

// What a game keeps for a player online (ADR 0150): named entries of text, usually JSON.

enum class DataKind {
    // The player's own, such as options or a chosen deck: their game changes it, so a cheater can
    // too. Never anything of value.
    Player,
    // What the game gives the player, such as coins or unlocked cards: only a dedicated server
    // changes it, and the player reads it.
    Server,
};

struct DataEntry {
    // The player's id, for a dedicated server; a player's own game may leave it empty.
    std::string player;
    DataKind kind = DataKind::Player;
    // 1 to 64 letters, digits, '_', '-' and '.'.
    std::string key;
    // UTF-8 text. Saving an entry with an empty value removes it.
    std::string value;
    // Which copy this is, as it was loaded or last saved; empty for one that isn't there. Saving
    // is refused when the entry is no longer this copy, so nobody's change is lost.
    std::string version;

    friend bool operator==(const DataEntry&, const DataEntry&) = default;
};

inline constexpr std::size_t k_longest_data_key = 64;
inline constexpr std::size_t k_longest_data_value = std::size_t{16} * 1024;
// Of each kind, for each player.
inline constexpr std::size_t k_most_data_entries = 32;
// In one save, and their values together.
inline constexpr std::size_t k_most_data_saved = 8;
inline constexpr std::size_t k_most_data_saved_bytes = std::size_t{64} * 1024;

[[nodiscard]] inline bool valid_data_key(std::string_view key) {
    return !key.empty() && key.size() <= k_longest_data_key && std::ranges::all_of(key, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-' || c == '.';
    });
}

// Whether `text` is UTF-8 without zero characters, which databases don't keep.
[[nodiscard]] inline bool valid_data_text(std::string_view text) {
    const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(text[at]); };
    for (std::size_t i = 0; i < text.size();) {
        const unsigned lead = byte(i);
        if (lead == 0) {
            return false;
        }
        const std::size_t more = lead < 0x80   ? 0
                                 : lead < 0xC2 ? 4
                                 : lead < 0xE0 ? 1
                                 : lead < 0xF0 ? 2
                                 : lead < 0xF5 ? 3
                                               : 4;
        if (more == 4 || i + more >= text.size()) {
            return false;
        }
        unsigned code = more == 0 ? lead : lead & (0x3FU >> more);
        for (std::size_t k = 1; k <= more; ++k) {
            if ((byte(i + k) & 0xC0U) != 0x80U) {
                return false;
            }
            code = (code << 6U) | (byte(i + k) & 0x3FU);
        }
        // Longer than needed, half of a pair, or past the last character.
        if ((more == 2 && (code < 0x800 || (code >= 0xD800 && code < 0xE000))) ||
            (more == 3 && (code < 0x10000 || code > 0x10FFFF))) {
            return false;
        }
        i += more + 1;
    }
    return true;
}

// Why these entries can't be saved together, or empty when they can. `as_server` for a dedicated
// server, which changes only what the game gives, as a player changes only their own.
[[nodiscard]] inline std::string_view data_problem(std::span<const DataEntry> entries,
                                                   bool as_server) {
    if (entries.empty() || entries.size() > k_most_data_saved) {
        return "Save 1 to 8 entries at a time";
    }
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const DataEntry& entry = entries[i];
        if (as_server != (entry.kind == DataKind::Server)) {
            return as_server ? "A server saves only what the game gives players"
                             : "Only a dedicated server saves what the game gives players";
        }
        if (as_server && entry.player.empty()) {
            return "Say whose entry it is";
        }
        if (!valid_data_key(entry.key)) {
            return "An entry's key is 1 to 64 letters, digits, '_', '-' and '.'";
        }
        if (entry.value.size() > k_longest_data_value) {
            return "An entry holds 16 KB at most";
        }
        if (!valid_data_text(entry.value)) {
            return "An entry holds UTF-8 text";
        }
        bytes += entry.value.size();
        for (std::size_t other = 0; other < i; ++other) {
            if (entries[other].player == entry.player && entries[other].key == entry.key) {
                return "Save each entry once";
            }
        }
    }
    return bytes > k_most_data_saved_bytes ? "Save 64 KB at a time at most" : "";
}

} // namespace dream::online_services
