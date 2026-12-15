#pragma once

#include "dream/core/result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace dream::net_crypto {

// The cryptography that encrypts a game's traffic (ADR 0118). A backend has the few pieces the
// runtime's EncryptedTransport needs: key pairs for a key exchange, the keys two ends agree on
// from them, a hash, and authenticated encryption, which fails to open anything changed on the
// way. Games use it through the runtime's Network, which encrypts every message when the project
// lists a backend that is available.

inline constexpr std::size_t k_key_size = 32;
// What seal adds to a message, so open can tell whether it was changed.
inline constexpr std::size_t k_tag_size = 16;
inline constexpr std::size_t k_nonce_size = 12;

using Key = std::array<std::byte, k_key_size>;
// Never used twice with the same key.
using Nonce = std::array<std::byte, k_nonce_size>;

struct KeyPair {
    Key public_key{};
    Key secret_key{};
};

// Which end of a connection: the one that connected, or the one that took the connection.
enum class Side : std::uint8_t {
    Client,
    Server,
};

// One end's keys for a connection: the other end's send key is this one's receive key.
struct SessionKeys {
    Key receive{};
    Key send{};
};

class CryptoBackend {
public:
    static constexpr std::string_view k_module_interface = "net_crypto";

    virtual ~CryptoBackend() = default;

    // Whether this backend encrypts. `null` doesn't, and its other calls fail.
    [[nodiscard]] virtual bool available() const = 0;

    // A new random key pair.
    [[nodiscard]] virtual core::Result<KeyPair> generate_key_pair() = 0;

    // The key pair of a secret key kept from an earlier generate_key_pair.
    [[nodiscard]] virtual core::Result<KeyPair> key_pair(const Key& secret_key) = 0;

    // The keys `own` and the other end's public key agree on. Fails for a public key that agrees
    // on nothing safe.
    [[nodiscard]] virtual core::Result<SessionKeys>
    session_keys(Side side, const KeyPair& own, const Key& other_public_key) = 0;

    // A 32-byte hash of `data`.
    [[nodiscard]] virtual core::Result<Key> hash(std::span<const std::byte> data) = 0;

    // Appends `message`, encrypted, and its tag to `out`: k_tag_size bytes more than the message.
    // `associated` is checked by open but not encrypted or sent.
    [[nodiscard]] virtual core::Result<void> seal(const Key& key, const Nonce& nonce,
                                                  std::span<const std::byte> associated,
                                                  std::span<const std::byte> message,
                                                  std::vector<std::byte>& out) = 0;

    // Appends the message `sealed` holds to `out`. Fails, appending nothing, when it was changed,
    // or sealed with another key, nonce or associated data.
    [[nodiscard]] virtual core::Result<void> open(const Key& key, const Nonce& nonce,
                                                  std::span<const std::byte> associated,
                                                  std::span<const std::byte> sealed,
                                                  std::vector<std::byte>& out) = 0;
};

} // namespace dream::net_crypto
