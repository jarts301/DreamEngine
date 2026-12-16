#include "dream/core/config.h"
#include "dream/core/user_files.h"
#include "dream/runtime/encrypted_transport.h"
#include "dream/runtime/network.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using net_crypto::Key;
using net_crypto::KeyPair;
using net_crypto::Nonce;
using net_crypto::SessionKeys;
using net_crypto::Side;
using runtime::EncryptedTransport;

namespace {

// Not cryptography: it agrees on keys from the two public keys alone, which real key exchange
// never allows. It is enough to check what EncryptedTransport does with keys: which messages it
// accepts, refuses and passes on.
class FakeCrypto final : public net_crypto::CryptoBackend {
public:
    bool available() const override {
        return true;
    }
    core::Result<KeyPair> generate_key_pair() override {
        Key secret{};
        ++s_made;
        for (std::size_t i = 0; i < secret.size(); ++i) {
            secret[i] = static_cast<std::byte>((s_made * 31 + i * 7) & 0xFF);
        }
        return key_pair(secret);
    }
    core::Result<KeyPair> key_pair(const Key& secret_key) override {
        KeyPair pair;
        pair.secret_key = secret_key;
        for (std::size_t i = 0; i < secret_key.size(); ++i) {
            pair.public_key[i] = secret_key[i] ^ std::byte{0xA5};
        }
        return pair;
    }
    core::Result<SessionKeys> session_keys(Side side, const KeyPair& own,
                                           const Key& other_public_key) override {
        std::vector<std::byte> shared(own.public_key.begin(), own.public_key.end());
        for (std::size_t i = 0; i < shared.size(); ++i) {
            shared[i] ^= other_public_key[i];
        }
        shared.push_back(std::byte{'c'});
        const Key to_server = hash(shared).value();
        shared.back() = std::byte{'s'};
        const Key to_client = hash(shared).value();
        return side == Side::Client ? SessionKeys{.receive = to_client, .send = to_server}
                                    : SessionKeys{.receive = to_server, .send = to_client};
    }
    core::Result<Key> hash(std::span<const std::byte> data) override {
        Key out{};
        std::uint64_t value = 1469598103934665603ULL;
        for (std::size_t round = 0; round < out.size(); ++round) {
            for (const std::byte b : data) {
                value = (value ^ std::to_integer<std::uint64_t>(b)) * 1099511628211ULL;
            }
            value = (value ^ round) * 1099511628211ULL;
            out[round] = static_cast<std::byte>(value >> 56);
        }
        return out;
    }
    core::Result<void> seal(const Key& key, const Nonce& nonce,
                            std::span<const std::byte> associated,
                            std::span<const std::byte> message,
                            std::vector<std::byte>& out) override {
        const std::size_t start = out.size();
        for (std::size_t i = 0; i < message.size(); ++i) {
            out.push_back(message[i] ^ key[i % key.size()] ^ nonce[i % nonce.size()]);
        }
        const Key tag =
            tag_of(key, nonce, associated, std::span<const std::byte>(out).subspan(start));
        out.insert(out.end(), tag.begin(), tag.begin() + net_crypto::k_tag_size);
        return {};
    }
    core::Result<void> open(const Key& key, const Nonce& nonce,
                            std::span<const std::byte> associated,
                            std::span<const std::byte> sealed,
                            std::vector<std::byte>& out) override {
        if (sealed.size() < net_crypto::k_tag_size) {
            return core::Error{core::ErrorCode::InvalidArgument, "short"};
        }
        const std::span<const std::byte> body = sealed.first(sealed.size() - net_crypto::k_tag_size);
        const Key tag = tag_of(key, nonce, associated, body);
        if (!std::equal(tag.begin(), tag.begin() + net_crypto::k_tag_size,
                        sealed.begin() + static_cast<std::ptrdiff_t>(body.size()))) {
            return core::Error{core::ErrorCode::InvalidArgument, "changed"};
        }
        for (std::size_t i = 0; i < body.size(); ++i) {
            out.push_back(body[i] ^ key[i % key.size()] ^ nonce[i % nonce.size()]);
        }
        return {};
    }

private:
    Key tag_of(const Key& key, const Nonce& nonce, std::span<const std::byte> associated,
               std::span<const std::byte> body) {
        std::vector<std::byte> all(key.begin(), key.end());
        all.insert(all.end(), nonce.begin(), nonce.end());
        all.insert(all.end(), associated.begin(), associated.end());
        all.insert(all.end(), body.begin(), body.end());
        return hash(all).value();
    }

    static inline std::size_t s_made = 0;
};

// Two ends joined in memory: end 0 hosts, end 1 connects. Each sees the other as peer 1. What one
// sends waits in the other's queue until it polls, where tests can change it.
struct Pipe {
    std::vector<Event> queue[2];
};

class PipeEnd final : public TransportBackend {
public:
    PipeEnd(Pipe& pipe, int end) : m_pipe(pipe), m_end(end) {}

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        for (int end = 0; end < 2; ++end) {
            Event connected;
            connected.kind = Event::Kind::Connected;
            connected.peer = 1;
            connected.address = "pipe";
            m_pipe.queue[end].push_back(connected);
        }
        return PeerId{1};
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId peer, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override {
        Event received;
        received.kind = Event::Kind::Received;
        received.peer = peer;
        received.channel = channel;
        received.delivery = delivery;
        received.data.assign(data.begin(), data.end());
        m_pipe.queue[1 - m_end].push_back(std::move(received));
        return {};
    }
    void disconnect(PeerId peer) override {
        for (int end = 0; end < 2; ++end) {
            Event left;
            left.kind = Event::Kind::Disconnected;
            left.peer = peer;
            m_pipe.queue[end].push_back(left);
        }
    }
    void poll(std::vector<Event>& events) override {
        std::vector<Event> taken = std::move(m_pipe.queue[m_end]);
        m_pipe.queue[m_end].clear();
        for (Event& event : taken) {
            events.push_back(std::move(event));
        }
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 27015;
    }
    void close() override {}

private:
    Pipe& m_pipe;
    int m_end = 0;
};

std::vector<std::byte> bytes(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    for (const int value : values) {
        out.push_back(static_cast<std::byte>(value));
    }
    return out;
}

struct Ends {
    Pipe pipe;
    double time = 0.0;
    std::unique_ptr<EncryptedTransport> host;
    std::unique_ptr<EncryptedTransport> guest;
    std::vector<Event> host_events;
    std::vector<Event> guest_events;

    explicit Ends(std::optional<Key> expected = {}, bool encrypting_guest = true) {
        FakeCrypto crypto;
        host = std::make_unique<EncryptedTransport>(
            std::make_unique<PipeEnd>(pipe, 0), std::make_unique<FakeCrypto>(),
            crypto.generate_key_pair().value(), std::nullopt, [this] { return time; });
        if (encrypting_guest) {
            guest = std::make_unique<EncryptedTransport>(
                std::make_unique<PipeEnd>(pipe, 1), std::make_unique<FakeCrypto>(),
                crypto.generate_key_pair().value(), expected, [this] { return time; });
        }
    }

    // Polls both ends until neither hears anything more.
    void settle() {
        host_events.clear();
        guest_events.clear();
        for (int round = 0; round < 6; ++round) {
            host->poll(host_events);
            if (guest) {
                guest->poll(guest_events);
            }
        }
    }

    [[nodiscard]] std::size_t count(const std::vector<Event>& events, Event::Kind kind) const {
        return static_cast<std::size_t>(std::count_if(
            events.begin(), events.end(), [kind](const Event& e) { return e.kind == kind; }));
    }

    void connect() {
        REQUIRE(host->host({}).has_value());
        REQUIRE(guest->connect({.address = "pipe"}).value() == 1);
        settle();
        REQUIRE(count(host_events, Event::Kind::Connected) == 1);
        REQUIRE(count(guest_events, Event::Kind::Connected) == 1);
    }
};

} // namespace

TEST_CASE("Keys read back as the text they show as") {
    Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::byte>(i * 8 + 1);
    }
    const std::string text = runtime::key_text(key);
    CHECK(text.size() == 64);
    CHECK(text.starts_with("0109111921"));
    CHECK(runtime::parse_key(text) == key);
    std::string upper = text;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](char c) { return static_cast<char>(std::toupper(c)); });
    CHECK(runtime::parse_key(upper) == key);
    CHECK_FALSE(runtime::parse_key(text.substr(1)).has_value());
    CHECK_FALSE(runtime::parse_key(text.substr(2) + "zz").has_value());
}

TEST_CASE("Encrypted ends connect and pass messages, which the wire never shows as they are") {
    Ends ends;
    ends.connect();
    CHECK(ends.guest_events[0].address == "pipe");
    CHECK(ends.guest->identity_of(1) == ends.host->public_key());

    const std::vector<std::byte> message = bytes({10, 20, 30, 40, 50, 60, 70, 80});
    REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, message).has_value());
    REQUIRE(ends.pipe.queue[0].size() == 1);
    const std::vector<std::byte>& wire = ends.pipe.queue[0][0].data;
    CHECK(wire.size() == message.size() + EncryptedTransport::k_overhead);
    CHECK(std::search(wire.begin(), wire.end(), message.begin(), message.end()) == wire.end());

    REQUIRE(ends.host->send(1, 0, Delivery::Reliable, bytes({1, 2, 3})).has_value());
    ends.settle();
    REQUIRE(ends.host_events.size() == 1);
    CHECK(ends.host_events[0].data == message);
    CHECK(ends.host_events[0].channel == 1);
    CHECK(ends.host_events[0].delivery == Delivery::Unreliable);
    REQUIRE(ends.guest_events.size() == 1);
    CHECK(ends.guest_events[0].data == bytes({1, 2, 3}));
    CHECK(ends.host->refused() == 0);
    CHECK(ends.guest->refused() == 0);
}

TEST_CASE("Nothing is sent to a peer before it is reported connected") {
    Ends ends;
    REQUIRE(ends.host->host({}).has_value());
    REQUIRE(ends.guest->connect({}).has_value());
    CHECK_FALSE(ends.guest->send(1, 0, Delivery::Reliable, bytes({1})).has_value());
    ends.host_events.clear();
    ends.host->poll(ends.host_events);
    CHECK(ends.host_events.empty());
    CHECK_FALSE(ends.host->send(1, 0, Delivery::Reliable, bytes({1})).has_value());
}

TEST_CASE("A host with the identity expected is accepted, and one with another refused") {
    FakeCrypto crypto;
    SUBCASE("the one expected") {
        Ends ends;
        ends.guest->set_server_key(ends.host->public_key());
        ends.connect();
        CHECK(ends.guest->refused() == 0);
    }
    SUBCASE("another") {
        Ends ends(crypto.generate_key_pair().value().public_key);
        REQUIRE(ends.host->host({}).has_value());
        REQUIRE(ends.guest->connect({}).has_value());
        ends.settle();
        CHECK(ends.count(ends.guest_events, Event::Kind::Connected) == 0);
        CHECK(ends.count(ends.guest_events, Event::Kind::Disconnected) == 1);
        // The host's game never hears of it.
        CHECK(ends.host_events.empty());
        CHECK(ends.guest->refused() == 1);
    }
}

TEST_CASE("A changed message is refused, and the connection goes on") {
    Ends ends;
    ends.connect();
    REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, bytes({1, 2, 3, 4})).has_value());
    ends.pipe.queue[0][0].data[10] ^= std::byte{1};
    REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, bytes({5, 6})).has_value());
    // Moved to another channel: its nonce no longer matches.
    REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, bytes({7})).has_value());
    ends.pipe.queue[0][2].channel = 0;
    ends.settle();
    REQUIRE(ends.host_events.size() == 1);
    CHECK(ends.host_events[0].data == bytes({5, 6}));
    CHECK(ends.host->refused() == 2);
}

TEST_CASE("A message sent again is refused") {
    Ends ends;
    ends.connect();
    REQUIRE(ends.guest->send(1, 0, Delivery::Reliable, bytes({1})).has_value());
    REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, bytes({2})).has_value());
    const std::vector<Event> sent = ends.pipe.queue[0];
    ends.settle();
    CHECK(ends.host_events.size() == 2);
    ends.pipe.queue[0] = sent;
    ends.settle();
    CHECK(ends.host_events.empty());
    CHECK(ends.host->refused() == 2);
}

TEST_CASE("Unreliable messages may come out of order, but not too late") {
    Ends ends;
    ends.connect();
    for (int i = 0; i < 300; ++i) {
        REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, bytes({i & 0xFF})).has_value());
    }
    std::vector<Event>& queue = ends.pipe.queue[0];
    // The last first, then the first ten, out of the window, then one 200 late, within it.
    std::vector<Event> reordered = {queue[299]};
    for (int i = 0; i < 10; ++i) {
        reordered.push_back(queue[static_cast<std::size_t>(i)]);
    }
    reordered.push_back(queue[99]);
    queue = reordered;
    ends.settle();
    REQUIRE(ends.host_events.size() == 2);
    CHECK(ends.host_events[0].data == bytes({299 & 0xFF}));
    CHECK(ends.host_events[1].data == bytes({99}));
    CHECK(ends.host->refused() == 10);
}

TEST_CASE("A peer that doesn't encrypt is disconnected, and its host's game never hears of it") {
    Ends ends({}, false);
    PipeEnd plain(ends.pipe, 1);
    REQUIRE(ends.host->host({}).has_value());
    REQUIRE(plain.connect({}).has_value());
    REQUIRE(plain.send(1, 0, Delivery::Reliable, bytes({7, 7, 7})).has_value());
    ends.settle();
    CHECK(ends.host_events.empty());
    CHECK(ends.host->refused() == 1);
    std::vector<Event> heard;
    plain.poll(heard);
    CHECK(std::any_of(heard.begin(), heard.end(),
                      [](const Event& e) { return e.kind == Event::Kind::Disconnected; }));
}

TEST_CASE("A handshake that doesn't finish in time ends the connection") {
    Ends ends;
    REQUIRE(ends.host->host({}).has_value());
    REQUIRE(ends.guest->connect({}).has_value());
    // The guest's hello never arrives, nor anything after it.
    ends.guest_events.clear();
    ends.guest->poll(ends.guest_events);
    ends.pipe.queue[0].erase(
        std::remove_if(ends.pipe.queue[0].begin(), ends.pipe.queue[0].end(),
                       [](const Event& e) { return e.kind == Event::Kind::Received; }),
        ends.pipe.queue[0].end());
    ends.host_events.clear();
    ends.host->poll(ends.host_events);
    ends.time = EncryptedTransport::k_handshake_timeout_ms + 1.0;
    ends.settle();
    CHECK(ends.host_events.empty());
    CHECK(ends.count(ends.guest_events, Event::Kind::Disconnected) == 1);
}

TEST_CASE("A peer that leaves is reported gone once") {
    Ends ends;
    ends.connect();
    ends.guest->disconnect(1);
    ends.settle();
    CHECK(ends.count(ends.host_events, Event::Kind::Disconnected) == 1);
    CHECK(ends.count(ends.guest_events, Event::Kind::Disconnected) == 1);
    CHECK_FALSE(ends.host->send(1, 0, Delivery::Reliable, bytes({1})).has_value());
}

TEST_CASE("The network reads its encryption settings") {
    const auto read = [](std::string_view text) {
        return runtime::Network::read_encryption(core::Config::parse(text).value());
    };
    CHECK(read("").value().key_file.empty());
    CHECK_FALSE(read("").value().server_key.has_value());
    const std::string key(64, 'a');
    const auto settings =
        read("[network.encryption]\nkey_file = \"k.txt\"\nserver_key = \"" + key + "\"");
    REQUIRE(settings.has_value());
    CHECK(settings.value().key_file == "k.txt");
    CHECK(settings.value().server_key == runtime::parse_key(key));
    CHECK_FALSE(read("[network.encryption]\nserver_key = \"abc\"").has_value());
    CHECK_FALSE(read("[network.encryption]\nkey_file = \"\"").has_value());
    // Empty means any host, as a setting given on the command line may need to say.
    CHECK_FALSE(read("[network.encryption]\nserver_key = \"\"").value().server_key.has_value());
}

TEST_CASE("The network keeps its identity in the key file") {
    std::map<std::string, std::string, std::less<>> stored;
    const core::UserFiles files{
        .read = [&](std::string_view path) -> core::Result<std::string> {
            const auto found = stored.find(path);
            if (found == stored.end()) {
                return core::Error{core::ErrorCode::NotFound, "none"};
            }
            return found->second;
        },
        .write = [&](std::string_view path, std::string_view text) -> core::Result<void> {
            stored[std::string(path)] = std::string(text);
            return {};
        },
    };
    const core::Config config =
        core::Config::parse("[network.encryption]\nkey_file = \"network_key.txt\"").value();
    Pipe pipe;

    runtime::Network first;
    REQUIRE(first.initialize(config, std::make_unique<PipeEnd>(pipe, 0),
                             std::make_unique<FakeCrypto>(), &files)
                .has_value());
    CHECK(first.encrypted());
    REQUIRE(stored.contains("network_key.txt"));
    const std::string key = first.key();
    CHECK(key.size() == 64);

    runtime::Network second;
    REQUIRE(second.initialize(config, std::make_unique<PipeEnd>(pipe, 0),
                              std::make_unique<FakeCrypto>(), &files)
                .has_value());
    CHECK(second.key() == key);

    runtime::Network without_file;
    REQUIRE(without_file
                .initialize(core::Config::parse("").value(), std::make_unique<PipeEnd>(pipe, 0),
                            std::make_unique<FakeCrypto>(), &files)
                .has_value());
    CHECK(without_file.key() != key);

    stored["network_key.txt"] = "not a key";
    runtime::Network broken;
    CHECK_FALSE(broken
                    .initialize(config, std::make_unique<PipeEnd>(pipe, 0),
                                std::make_unique<FakeCrypto>(), &files)
                    .has_value());

    runtime::Network plain;
    REQUIRE(plain.initialize(config, std::make_unique<PipeEnd>(pipe, 0)).has_value());
    CHECK_FALSE(plain.encrypted());
    CHECK(plain.key().empty());
}

namespace {

// A message changed as a bad network or a changed program could: bits flipped, cut short, bytes
// put in or added, or none of it the message's own. The same seed gives the same messages.
std::vector<std::byte> mutated(const std::vector<std::byte>& message, std::mt19937& random) {
    std::vector<std::byte> bytes = message;
    const auto any = [&random](std::size_t below) {
        return below == 0 ? std::size_t{0} : std::uniform_int_distribution<std::size_t>(0, below - 1)(random);
    };
    switch (any(5)) {
    case 0:
        for (std::size_t i = 0, flips = 1 + any(4); i < flips && !bytes.empty(); ++i) {
            bytes[any(bytes.size())] ^= static_cast<std::byte>(1u << any(8));
        }
        break;
    case 1:
        bytes.resize(any(bytes.size() + 1));
        break;
    case 2:
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(any(bytes.size() + 1)),
                     static_cast<std::byte>(any(256)));
        break;
    case 3:
        for (std::size_t i = 0, more = 1 + any(64); i < more; ++i) {
            bytes.push_back(static_cast<std::byte>(any(256)));
        }
        break;
    default:
        bytes.resize(any(256));
        for (std::byte& value : bytes) {
            value = static_cast<std::byte>(any(256));
        }
        break;
    }
    return bytes;
}

} // namespace

TEST_CASE("Encrypted ends pass nothing on from broken and hostile messages") {
    Ends ends;
    ends.connect();
    REQUIRE(ends.guest->send(1, 1, Delivery::Unreliable, bytes({1, 2, 3, 4, 5})).has_value());
    const Event sealed = ends.pipe.queue[0][0];
    ends.pipe.queue[0].clear();

    std::mt19937 random(121);
    std::size_t same = 0;
    for (int round = 0; round < 200; ++round) {
        for (int i = 0; i < 100; ++i) {
            Event changed = sealed;
            changed.data = mutated(sealed.data, random);
            same += changed.data == sealed.data ? 1 : 0;
            ends.pipe.queue[0].push_back(std::move(changed));
        }
        ends.settle();
        for (const Event& event : ends.host_events) {
            // Only an unchanged copy, once, is the guest's own message.
            CHECK(event.kind == Event::Kind::Received);
            CHECK(event.data == bytes({1, 2, 3, 4, 5}));
        }
    }
    CHECK(ends.host->refused() >= 20'000 - same);
    // The connection goes on.
    REQUIRE(ends.guest->send(1, 1, Delivery::Reliable, bytes({9})).has_value());
    ends.settle();
    REQUIRE(ends.host_events.size() == 1);
    CHECK(ends.host_events[0].data == bytes({9}));
}

TEST_CASE("A host passes nothing on from a peer whose handshake is broken") {
    std::vector<std::byte> hello;
    {
        Ends sample;
        REQUIRE(sample.host->host({}).has_value());
        REQUIRE(sample.guest->connect({.address = "pipe"}).has_value());
        std::vector<Event> heard;
        sample.guest->poll(heard);
        for (const Event& event : sample.pipe.queue[0]) {
            if (event.kind == Event::Kind::Received) {
                hello = event.data;
            }
        }
    }
    REQUIRE_FALSE(hello.empty());
    std::mt19937 random(121);
    for (int round = 0; round < 2'000; ++round) {
        Ends ends({}, false);
        REQUIRE(ends.host->host({}).has_value());
        ends.pipe.queue[0].push_back(Event{.kind = Event::Kind::Connected, .peer = 7});
        for (int i = 0; i < 3; ++i) {
            ends.pipe.queue[0].push_back(Event{.kind = Event::Kind::Received,
                                               .peer = 7,
                                               .channel = 0,
                                               .data = mutated(hello, random)});
        }
        ends.settle();
        for (const Event& event : ends.host_events) {
            CHECK(event.kind != Event::Kind::Received);
        }
    }
}
