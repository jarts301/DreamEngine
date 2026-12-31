#pragma once

#include "dream/core/result.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dream::core {

using ConfigValue = std::variant<bool, std::int64_t, double, std::string, std::vector<std::string>,
                                 std::vector<double>>;

// Values read from TOML text. Keys use dotted paths, so `rhi` under `[modules.windows]` is
// "modules.windows.rhi". Supported values are booleans, integers, floats, strings, arrays of strings
// and arrays of numbers; anything else is a parse error.
//
// Getters return nothing when the key is missing or holds a different type.
class Config {
public:
    [[nodiscard]] static Result<Config> parse(std::string_view text);

    // One setting given as `key=value`, as on a program's command line (ADR 0117), such as
    // `duo.port=27016` or `app.title=My server`. The value is read as TOML, so `27016` is an
    // integer, `true` a boolean and `["enet"]` a list, and as text when it isn't TOML, so
    // `127.0.0.1` needs no quotes. Fails when there is no `=` or the key isn't a dotted path of
    // letters, digits, `_` and `-`.
    [[nodiscard]] static Result<Config> parse_setting(std::string_view assignment);

    // Puts `other`'s values over these: each replaces the value at the same key, and the rest
    // stay. With `from_table`, only the values inside that table of `other`, with its name taken
    // off their keys, so merging a config's own "server" table puts `server.app.max_fps` at
    // `app.max_fps`.
    void merge(const Config& other, std::string_view from_table = {});

    // Puts what is inside `from_table` of `other` inside `table`, which exists from then on, even
    // with nothing in it. Each value replaces the one at the same key, and the rest stay.
    void merge_into(std::string_view table, const Config& other, std::string_view from_table);

    // Replaces the value, or adds it, with the tables it is inside.
    void set(std::string_view key, ConfigValue value);

    [[nodiscard]] bool contains(std::string_view key) const;
    [[nodiscard]] bool has_table(std::string_view table) const {
        return m_tables.contains(table);
    }

    // The names of the values directly inside a table, sorted. Nested tables are not included. An
    // empty `table` means the top level. The returned views are valid for as long as this Config
    // exists.
    [[nodiscard]] std::vector<std::string_view> keys_in(std::string_view table) const;

    // The names of the tables directly inside a table, sorted. An empty `table` means the top level.
    [[nodiscard]] std::vector<std::string_view> tables_in(std::string_view table) const;

    [[nodiscard]] std::optional<bool> get_bool(std::string_view key) const;
    [[nodiscard]] std::optional<std::int64_t> get_int(std::string_view key) const;

    // Also accepts an integer value, so `speed = 2` can be read as a float. TOML's `nan` isn't a
    // number, here or in a list: it would pass checks such as `value < 0`.
    [[nodiscard]] std::optional<double> get_float(std::string_view key) const;

    // The returned views are valid for as long as this Config exists.
    [[nodiscard]] std::optional<std::string_view> get_string(std::string_view key) const;
    [[nodiscard]] std::optional<std::span<const std::string>>
    get_string_list(std::string_view key) const;

    // Integers and floats can be mixed in the array. An empty array is also accepted.
    [[nodiscard]] std::optional<std::span<const double>>
    get_float_list(std::string_view key) const;

    // The value at `key`, whatever its type, or null. Valid for as long as this Config exists.
    [[nodiscard]] const ConfigValue* value(std::string_view key) const {
        return find(key);
    }

private:
    [[nodiscard]] const ConfigValue* find(std::string_view key) const;
    // Adds the tables that `key` is inside.
    void add_tables_of(std::string_view key);

    std::map<std::string, ConfigValue, std::less<>> m_values;

    // Kept separately so that a table with nothing in it still exists.
    std::set<std::string, std::less<>> m_tables;
};

} // namespace dream::core
