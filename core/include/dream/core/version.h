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

// Orders two versions written as text, such as a game's "1.4.2" and "1.10": part by part between
// the dots, numbers as numbers and other parts as text, a missing part counting as 0. Anything
// after a '-', such as "-beta.2", comes before the same version without it. Negative when `a`
// comes first, 0 when they are the same version, positive when `b` does.
[[nodiscard]] int compare_versions(std::string_view a, std::string_view b) noexcept;

} // namespace dream::core
