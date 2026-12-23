#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace dream::tools {

// A PNG of four bytes per pixel, row by row from the top. Packed fast rather than small, as it only
// goes to the texture cooker. Empty if it can't be made.
[[nodiscard]] std::vector<std::byte> encode_png(std::uint32_t width, std::uint32_t height,
                                                std::span<const std::byte> pixels);

} // namespace dream::tools
