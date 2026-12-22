// Everything between the transport and the game, as a host and as a guest: connections that come
// back, the relay's player side, the limits and, half of the time, the encryption, whose messages
// here only need the right form, so that what is inside them is reached.
#include "fuzz.h"

#include "dream/runtime/network.h"
#include "dream/runtime/relay.h"

using namespace dream;

namespace {

// Not encryption: a message is itself and an empty tag.
class OpenCrypto final : public net_crypto::CryptoBackend {
public:
    [[nodiscard]] bool available() const override {
        return true;
    }
    [[nodiscard]] core::Result<net_crypto::KeyPair> generate_key_pair() override {
        return net_crypto::KeyPair{};
    }
    [[nodiscard]] core::Result<net_crypto::KeyPair>
    key_pair(const net_crypto::Key& /*secret_key*/) override {
        return net_crypto::KeyPair{};
    }
    [[nodiscard]] core::Result<net_crypto::SessionKeys>
    session_keys(net_crypto::Side /*side*/, const net_crypto::KeyPair& /*own*/,
                 const net_crypto::Key& /*other_public_key*/) override {
        return net_crypto::SessionKeys{};
    }
    [[nodiscard]] core::Result<net_crypto::Key> hash(std::span<const std::byte> /*data*/) override {
        return net_crypto::Key{};
    }
    [[nodiscard]] core::Result<void> seal(const net_crypto::Key& /*key*/,
                                          const net_crypto::Nonce& /*nonce*/,
                                          std::span<const std::byte> /*associated*/,
                                          std::span<const std::byte> message,
                                          std::vector<std::byte>& out) override {
        out.insert(out.end(), message.begin(), message.end());
        out.resize(out.size() + net_crypto::k_tag_size);
        return {};
    }
    [[nodiscard]] core::Result<void> open(const net_crypto::Key& /*key*/,
                                          const net_crypto::Nonce& /*nonce*/,
                                          std::span<const std::byte> /*associated*/,
                                          std::span<const std::byte> sealed,
                                          std::vector<std::byte>& out) override {
        if (sealed.size() < net_crypto::k_tag_size) {
            return core::Error{core::ErrorCode::InvalidArgument, "too short"};
        }
        out.assign(sealed.begin(), sealed.end() - net_crypto::k_tag_size);
        return {};
    }
};

} // namespace

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const core::Config config =
        core::Config::parse("[network]\nversion = \"1\"\n[network.limits]\n"
                            "messages_per_second = 0\nbytes_per_second = 0\n"
                            "[network.connections]\nattempts_per_minute = 0\n"
                            "[network.relay]\naddress = \"relay\"\nport = 1\n")
            .value();
    fuzz::Input input(data, size);
    const std::uint8_t mode = input.u8();
    std::vector<net_transport::Event> inbox;
    runtime::Network network;
    if (!network
             .initialize(config, std::make_unique<fuzz::HostileTransport>(inbox),
                         (mode & 4U) != 0 ? std::make_unique<OpenCrypto>() : nullptr)
             .has_value()) {
        std::abort();
    }
    switch (mode & 3U) {
    case 0:
        static_cast<void>(network.host({.port = 1, .channels = 4, .game = "game"}));
        break;
    case 1:
        static_cast<void>(
            network.connect({.address = "host", .port = 1, .channels = 4, .game = "game"}));
        break;
    case 2:
        static_cast<void>(
            network.host({.address = "relay", .port = 1, .channels = 3, .game = "game"}));
        break;
    default:
        static_cast<void>(
            network.connect({.address = "relay:K7QX2", .channels = 3, .game = "game"}));
        break;
    }
    for (int step = 0; step < 64 && !input.empty(); ++step) {
        inbox.push_back(fuzz::next_event(input));
        network.update();
        network.send_to_all(1, net_transport::Delivery::Reliable, {});
    }
    network.close();
    return 0;
}
