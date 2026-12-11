#pragma once

#include "dream/core/result.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace dream::localization {

// One language's translations of a game's text (ADR 0098), read from a file in the format of the
// project's localization module. The runtime's Localization picks the language, finds a key's
// message, chooses its plural form and fills in its values; a module only reads files. The
// engine's backends are `po`, gettext's format, which translators' tools read and write, and
// `null`, which reads nothing, so every key shows as itself.

struct Catalog {
    // Each key's message: one form, or one per plural form, in the language's order.
    std::map<std::string, std::vector<std::string>, std::less<>> messages;
    // Which plural form to use for a count, an index into a message's forms. English's is
    // n != 1, giving 0 for one and 1 for the rest.
    std::function<std::size_t(std::uint64_t count)> plural_form;
};

class CatalogFormat {
public:
    static constexpr std::string_view k_module_interface = "localization";

    virtual ~CatalogFormat() = default;

    // The extension of the format's files, without the dot, such as "po": a language's file is
    // "<folder>/<language>.<extension>". Empty for a format that reads no files, as `null`.
    [[nodiscard]] virtual std::string_view file_extension() const = 0;

    // Reads one language's file.
    [[nodiscard]] virtual core::Result<Catalog> parse(std::string_view text) const = 0;
};

} // namespace dream::localization
