#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace dream::core {

// SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104), for checking what another program signed with
// a secret both know, such as a relay's tickets from online services (ADR 0123). Not for keeping
// secrets: encryption is net_crypto's.
using Sha256Digest = std::array<std::uint8_t, 32>;

[[nodiscard]] Sha256Digest sha256(std::span<const std::byte> data);
[[nodiscard]] Sha256Digest sha256(std::string_view text);

[[nodiscard]] Sha256Digest hmac_sha256(std::string_view key, std::string_view message);

// Lowercase hexadecimal, two digits a byte.
[[nodiscard]] std::string hex(const Sha256Digest& digest);

// Whether two texts are the same, taking as long whatever they hold, so a forger can't learn how
// much of a signature was right from how long the check took.
[[nodiscard]] bool same_in_constant_time(std::string_view a, std::string_view b);

} // namespace dream::core
