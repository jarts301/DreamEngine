#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/net_crypto/net_crypto.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_crypto_sodium(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::net_crypto;

namespace {

std::unique_ptr<CryptoBackend> make() {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_net_crypto_sodium(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<CryptoBackend>(std::vector<std::string>{"sodium"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

std::vector<std::byte> text(std::string_view value) {
    std::vector<std::byte> out;
    for (const char c : value) {
        out.push_back(static_cast<std::byte>(c));
    }
    return out;
}

} // namespace

TEST_CASE("Both ends agree on keys, each one's send key the other's receive key") {
    const std::unique_ptr<CryptoBackend> crypto = make();
    REQUIRE(crypto->available());
    const KeyPair client = crypto->generate_key_pair().value();
    const KeyPair server = crypto->generate_key_pair().value();
    CHECK(client.public_key != server.public_key);

    const SessionKeys at_client =
        crypto->session_keys(Side::Client, client, server.public_key).value();
    const SessionKeys at_server =
        crypto->session_keys(Side::Server, server, client.public_key).value();
    CHECK(at_client.send == at_server.receive);
    CHECK(at_client.receive == at_server.send);
    CHECK(at_client.send != at_client.receive);

    // A third key pair agrees on other keys.
    const KeyPair other = crypto->generate_key_pair().value();
    const SessionKeys at_other =
        crypto->session_keys(Side::Server, other, client.public_key).value();
    CHECK(at_other.receive != at_client.send);
}

TEST_CASE("A secret key gives back its key pair") {
    const std::unique_ptr<CryptoBackend> crypto = make();
    const KeyPair pair = crypto->generate_key_pair().value();
    const KeyPair again = crypto->key_pair(pair.secret_key).value();
    CHECK(again.public_key == pair.public_key);
}

TEST_CASE("A public key of zeros agrees on nothing") {
    const std::unique_ptr<CryptoBackend> crypto = make();
    const KeyPair pair = crypto->generate_key_pair().value();
    CHECK_FALSE(crypto->session_keys(Side::Client, pair, Key{}).has_value());
}

TEST_CASE("The hash depends on every byte") {
    const std::unique_ptr<CryptoBackend> crypto = make();
    const Key a = crypto->hash(text("arcade")).value();
    CHECK(a == crypto->hash(text("arcade")).value());
    CHECK(a != crypto->hash(text("arcadf")).value());
}

TEST_CASE("Sealed messages open only unchanged, with their key, nonce and associated data") {
    const std::unique_ptr<CryptoBackend> crypto = make();
    const Key key = crypto->hash(text("key")).value();
    Nonce nonce{};
    nonce[0] = std::byte{7};
    const std::vector<std::byte> associated = text("header");
    const std::vector<std::byte> message = text("knock the crates down");

    std::vector<std::byte> sealed = {std::byte{0xAB}};
    REQUIRE(crypto->seal(key, nonce, associated, message, sealed).has_value());
    REQUIRE(sealed.size() == 1 + message.size() + k_tag_size);
    CHECK(sealed[0] == std::byte{0xAB});
    const std::span<const std::byte> body = std::span<const std::byte>(sealed).subspan(1);
    CHECK_FALSE(std::equal(message.begin(), message.end(), body.begin()));

    std::vector<std::byte> opened;
    REQUIRE(crypto->open(key, nonce, associated, body, opened).has_value());
    CHECK(opened == message);

    std::vector<std::byte> out;
    std::vector<std::byte> changed(body.begin(), body.end());
    changed[3] ^= std::byte{1};
    CHECK_FALSE(crypto->open(key, nonce, associated, changed, out).has_value());
    CHECK(out.empty());

    Nonce other_nonce = nonce;
    other_nonce[0] = std::byte{8};
    CHECK_FALSE(crypto->open(key, other_nonce, associated, body, out).has_value());
    CHECK_FALSE(crypto->open(key, nonce, text("headex"), body, out).has_value());
    const Key other_key = crypto->hash(text("other")).value();
    CHECK_FALSE(crypto->open(other_key, nonce, associated, body, out).has_value());
    CHECK_FALSE(crypto->open(key, nonce, associated, body.first(k_tag_size - 1), out).has_value());
    CHECK(out.empty());
}

TEST_CASE("An empty message seals to its tag alone") {
    const std::unique_ptr<CryptoBackend> crypto = make();
    const Key key = crypto->hash(text("key")).value();
    std::vector<std::byte> sealed;
    REQUIRE(crypto->seal(key, Nonce{}, {}, {}, sealed).has_value());
    CHECK(sealed.size() == k_tag_size);
    std::vector<std::byte> opened;
    REQUIRE(crypto->open(key, Nonce{}, {}, sealed, opened).has_value());
    CHECK(opened.empty());
}
