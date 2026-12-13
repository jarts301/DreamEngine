#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace dream::modules {

// Which way a line of text runs where its characters don't say, such as punctuation between
// Hebrew and English words. Auto takes the direction of the line's first letter.
enum class TextDirection : std::uint8_t { Auto, LeftToRight, RightToLeft };

// Whether a line can look different from how it is stored, so most text skips display_order.
[[nodiscard]] bool needs_display_order(std::string_view line, TextDirection direction) noexcept;

// One line of UTF-8 as it is drawn from left to right (ADR 0107): its words in the order Unicode's
// bidirectional algorithm gives, with brackets mirrored, and Arabic letters in the shapes they
// take joined to their neighbors, as Unicode's presentation forms. Drawing the result one
// character after another shows the line as its readers expect, with a font that has those forms.
// Characters that only direct the order or the joining are left out.
[[nodiscard]] std::string display_order(std::string_view line, TextDirection direction);

} // namespace dream::modules
