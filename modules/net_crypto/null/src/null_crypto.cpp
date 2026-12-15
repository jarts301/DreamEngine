// No encryption (ADR 0118): every call fails, so the runtime's Network sends messages as they are.

#include "dream/core/module_registry.h"
#include "dream/net_crypto/net_crypto.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace net_crypto;

core::Error no_encryption() {
    return core::Error{core::ErrorCode::NotFound, "This project has no encryption module"};
}

class NullCrypto final : public CryptoBackend {
public:
    bool available() const override {
        return false;
    }
    core::Result<KeyPair> generate_key_pair() override {
        return no_encryption();
    }
    core::Result<KeyPair> key_pair(const Key& /*secret_key*/) override {
        return no_encryption();
    }
    core::Result<SessionKeys> session_keys(Side /*side*/, const KeyPair& /*own*/,
                                           const Key& /*other_public_key*/) override {
        return no_encryption();
    }
    core::Result<Key> hash(std::span<const std::byte> /*data*/) override {
        return no_encryption();
    }
    core::Result<void> seal(const Key& /*key*/, const Nonce& /*nonce*/,
                            std::span<const std::byte> /*associated*/,
                            std::span<const std::byte> /*message*/,
                            std::vector<std::byte>& /*out*/) override {
        return no_encryption();
    }
    core::Result<void> open(const Key& /*key*/, const Nonce& /*nonce*/,
                            std::span<const std::byte> /*associated*/,
                            std::span<const std::byte> /*sealed*/,
                            std::vector<std::byte>& /*out*/) override {
        return no_encryption();
    }
};

core::Result<std::unique_ptr<CryptoBackend>> create(const core::Config& /*config*/) {
    return std::unique_ptr<CryptoBackend>{std::make_unique<NullCrypto>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_crypto_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<CryptoBackend>{.name = "null", .create = &create});
}

} // namespace dream::modules
