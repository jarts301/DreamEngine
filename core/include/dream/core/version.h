#pragma once

#include <compare>
#include <cstdint>
#include <string_view>

namespace dream::core {

// The fields avoid the names `major` and `minor`, which Android's system headers can define as
// macros.
struct Version {
    std::uint16_t major_number = 0;
    std::uint16_t minor_number = 0;
    std::uint16_t patch_number = 0;

    constexpr auto operator<=>(const Version&) const = default;
};

[[nodiscard]] Version engine_version() noexcept;

// The engine's full version as text: the three numbers, and a release's beta after them, such as
// "0.3.0-beta.2". The numbers are engine_version()'s. See docs/release-plan.md.
[[nodiscard]] std::string_view engine_version_text() noexcept;

} // namespace dream::core
