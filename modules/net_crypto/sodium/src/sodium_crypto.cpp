// Encryption with libsodium (ADR 0118): X25519 key exchange (crypto_kx), BLAKE2b
// (crypto_generichash) and ChaCha20-Poly1305 in its IETF form, with 12-byte nonces.

#include "dream/core/module_registry.h"
#include "dream/net_crypto/net_crypto.h"

#include <sodium.h>

#include <memory>

namespace dream::modules {
namespace {

using namespace net_crypto;

static_assert(k_key_size == crypto_kx_PUBLICKEYBYTES && k_key_size == crypto_kx_SECRETKEYBYTES &&
              k_key_size == crypto_kx_SESSIONKEYBYTES);
static_assert(k_key_size == crypto_aead_chacha20poly1305_ietf_KEYBYTES);
static_assert(k_nonce_size == crypto_aead_chacha20poly1305_ietf_NPUBBYTES);
static_assert(k_tag_size == crypto_aead_chacha20poly1305_ietf_ABYTES);

auto* bytes(std::byte* data) {
    return reinterpret_cast<unsigned char*>(data);
}
const auto* bytes(const std::byte* data) {
    return reinterpret_cast<const unsigned char*>(data);
}

class SodiumCrypto final : public CryptoBackend {
public:
    bool available() const override {
        return true;
    }

    core::Result<KeyPair> generate_key_pair() override {
        KeyPair pair;
        if (crypto_kx_keypair(bytes(pair.public_key.data()), bytes(pair.secret_key.data())) != 0) {
            return core::Error{core::ErrorCode::Unknown, "libsodium made no key pair"};
        }
        return pair;
    }

    core::Result<KeyPair> key_pair(const Key& secret_key) override {
        KeyPair pair;
        pair.secret_key = secret_key;
        if (crypto_scalarmult_base(bytes(pair.public_key.data()), bytes(secret_key.data())) != 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "That isn't a secret key"};
        }
        return pair;
    }

    core::Result<SessionKeys> session_keys(Side side, const KeyPair& own,
                                           const Key& other_public_key) override {
        SessionKeys keys;
        const int agreed =
            side == Side::Client
                ? crypto_kx_client_session_keys(
                      bytes(keys.receive.data()), bytes(keys.send.data()),
                      bytes(own.public_key.data()), bytes(own.secret_key.data()),
                      bytes(other_public_key.data()))
                : crypto_kx_server_session_keys(
                      bytes(keys.receive.data()), bytes(keys.send.data()),
                      bytes(own.public_key.data()), bytes(own.secret_key.data()),
                      bytes(other_public_key.data()));
        if (agreed != 0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The other end's public key agrees on no safe keys"};
        }
        return keys;
    }

    core::Result<Key> hash(std::span<const std::byte> data) override {
        Key out;
        if (crypto_generichash(bytes(out.data()), out.size(), bytes(data.data()), data.size(),
                               nullptr, 0) != 0) {
            return core::Error{core::ErrorCode::Unknown, "libsodium hashed nothing"};
        }
        return out;
    }

    core::Result<void> seal(const Key& key, const Nonce& nonce,
                            std::span<const std::byte> associated,
                            std::span<const std::byte> message,
                            std::vector<std::byte>& out) override {
        const std::size_t start = out.size();
        out.resize(start + message.size() + k_tag_size);
        unsigned long long length = 0;
        crypto_aead_chacha20poly1305_ietf_encrypt(
            bytes(out.data() + start), &length, bytes(message.data()), message.size(),
            bytes(associated.data()), associated.size(), nullptr, bytes(nonce.data()),
            bytes(key.data()));
        out.resize(start + static_cast<std::size_t>(length));
        return {};
    }

    core::Result<void> open(const Key& key, const Nonce& nonce,
                            std::span<const std::byte> associated,
                            std::span<const std::byte> sealed,
                            std::vector<std::byte>& out) override {
        if (sealed.size() < k_tag_size) {
            return core::Error{core::ErrorCode::InvalidArgument, "The message is too short"};
        }
        const std::size_t start = out.size();
        out.resize(start + sealed.size() - k_tag_size);
        unsigned long long length = 0;
        if (crypto_aead_chacha20poly1305_ietf_decrypt(
                bytes(out.data() + start), &length, nullptr, bytes(sealed.data()), sealed.size(),
                bytes(associated.data()), associated.size(), bytes(nonce.data()),
                bytes(key.data())) != 0) {
            out.resize(start);
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The message was changed, or sealed with another key"};
        }
        out.resize(start + static_cast<std::size_t>(length));
        return {};
    }
};

core::Result<std::unique_ptr<CryptoBackend>> create(const core::Config& /*config*/) {
    // Safe to call more than once, and from more than one thread.
    if (sodium_init() < 0) {
        return core::Error{core::ErrorCode::Unknown, "libsodium couldn't start"};
    }
    return std::unique_ptr<CryptoBackend>{std::make_unique<SodiumCrypto>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_crypto_sodium(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<CryptoBackend>{.name = "sodium", .create = &create});
}

} // namespace dream::modules
