#include "dream/core/config.h"
#include "dream/runtime/network.h"
#include "dream/runtime/rollback.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using net_rollback::Request;
using net_rollback::RollbackBackend;
using net_rollback::SessionDesc;
using runtime::NetReader;
using runtime::NetWriter;
using runtime::Rollback;

namespace {

// Messages this end sends, and events for it to read.
struct Wire {
    std::vector<std::pair<PeerId, Event>> sent;
    std::deque<Event> inbox;
};

class WireTransport final : public TransportBackend {
public:
    explicit WireTransport(Wire& wire) : m_wire(wire) {}

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        return PeerId{1};
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId peer, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override {
        m_wire.sent.emplace_back(peer, Event{.kind = Event::Kind::Received,
                                             .peer = peer,
                                             .channel = channel,
                                             .delivery = delivery,
                                             .data = {data.begin(), data.end()}});
        return {};
    }
    void disconnect(PeerId /*peer*/) override {}
    void poll(std::vector<Event>& events) override {
        for (Event& event : m_wire.inbox) {
            events.push_back(std::move(event));
        }
        m_wire.inbox.clear();
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 0;
    }
    void close() override {}

private:
    Wire& m_wire;
};

// What the runtime asked of the backend, and the requests it gives at the next advance.
struct Script {
    std::optional<SessionDesc> started;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> saved;
    std::vector<std::pair<std::uint8_t, std::vector<std::byte>>> read;
    std::vector<std::uint8_t> written;
    std::vector<std::vector<std::byte>> local_inputs;
    std::vector<Request> next;
    bool can_advance = true;
    float ahead = 0.0f;
};

class ScriptBackend final : public RollbackBackend {
public:
    explicit ScriptBackend(Script& script) : m_script(script) {}

    bool available() const override {
        return true;
    }
    void start(const SessionDesc& desc) override {
        m_script.started = desc;
    }
    void stop() override {}
    std::uint32_t frame() const override {
        return m_frame;
    }
    bool can_advance() const override {
        return m_script.can_advance;
    }
    void advance(std::span<const std::byte> local_input, std::vector<Request>& requests) override {
        m_script.local_inputs.emplace_back(local_input.begin(), local_input.end());
        for (Request& request : m_script.next) {
            if (request.kind == Request::Kind::Advance && !request.replaying) {
                m_frame = request.frame + 1;
            }
            requests.push_back(std::move(request));
        }
        m_script.next.clear();
    }
    void saved(std::uint32_t frame, std::uint64_t checksum) override {
        m_script.saved.emplace_back(frame, checksum);
    }
    void read(std::uint8_t player, std::span<const std::byte> message) override {
        m_script.read.emplace_back(player, std::vector<std::byte>(message.begin(), message.end()));
    }
    void write(std::uint8_t player, std::vector<std::byte>& message) override {
        m_script.written.push_back(player);
        message = {std::byte{'M'}, static_cast<std::byte>(player)};
    }
    float frames_ahead(std::uint8_t /*player*/) const override {
        return m_script.ahead;
    }
    std::optional<std::uint64_t> confirmed_checksum(std::uint32_t /*frame*/) const override {
        return std::nullopt;
    }
    std::optional<std::uint32_t> confirmed_frame() const override {
        return std::nullopt;
    }
    net_rollback::Stats stats() const override {
        return {};
    }

private:
    Script& m_script;
    std::uint32_t m_frame = 0;
};

Request advance(std::uint32_t frame, int a, int b, bool replaying = false) {
    return Request{.kind = Request::Kind::Advance,
                   .frame = frame,
                   .inputs = {{static_cast<std::byte>(a)}, {static_cast<std::byte>(b)}},
                   .replaying = replaying};
}

// A counter, played from both players' inputs.
struct Game {
    std::int32_t value = 0;
    std::vector<bool> replays;
    std::vector<std::uint32_t> frames;

    void attach(Rollback& rollback) {
        rollback.on_save = [this](NetWriter& writer) { writer.put(value); };
        rollback.on_load = [this](NetReader& reader) {
            value = reader.get<std::int32_t>();
            return reader.ok();
        };
        rollback.on_advance = [this](std::uint32_t frame,
                                     std::span<const std::vector<std::byte>> inputs,
                                     bool replaying) {
            frames.push_back(frame);
            for (const std::vector<std::byte>& input : inputs) {
                value = value * 10 + (input.empty() ? 0 : static_cast<int>(input[0]));
            }
            replays.push_back(replaying);
        };
    }
};

struct End {
    Wire wire;
    Script script;
    runtime::Network network;
    Rollback rollback;
    Game game;

    explicit End(const std::string& toml = "") {
        // These check what is above the network: its connections are the transport's own.
        const core::Config config =
            core::Config::parse(std::string(toml) + "\n[network.reconnect]\nenabled = false\n").value();
        REQUIRE(network.initialize(config, std::make_unique<WireTransport>(wire)).has_value());
        REQUIRE(rollback.initialize(config, std::make_unique<ScriptBackend>(script), network)
                    .has_value());
        game.attach(rollback);
    }
};

} // namespace

TEST_CASE("Rollback reads its settings, and refuses ones out of range") {
    const auto read = [](const std::string& toml) {
        return Rollback::read_settings(core::Config::parse(toml).value());
    };
    const core::Result<runtime::RollbackSettings> defaults = read("");
    REQUIRE(defaults.has_value());
    CHECK(defaults.value().input_delay == 2);
    CHECK(defaults.value().max_prediction == 8);
    const core::Result<runtime::RollbackSettings> given =
        read("[rollback]\ninput_delay = 0\nmax_prediction = 12\nchecksum_interval = 0\n");
    REQUIRE(given.has_value());
    CHECK(given.value().input_delay == 0);
    CHECK(given.value().max_prediction == 12);
    CHECK(given.value().checksum_interval == 0);
    CHECK_FALSE(read("[rollback]\ninput_delay = -1\n").has_value());
    CHECK_FALSE(read("[rollback]\nmax_prediction = 0\n").has_value());
}

TEST_CASE("Rollback starts a match only with a backend and two to eight players") {
    runtime::Network network;
    Rollback none;
    const core::Config config = core::Config::parse("").value();
    REQUIRE(none.initialize(config, nullptr, network).has_value());
    const std::vector<PeerId> two{0, 5};
    CHECK_FALSE(none.start(two, 0).has_value());

    End end("[rollback]\ninput_delay = 3\n");
    const std::vector<PeerId> one{0};
    CHECK_FALSE(end.rollback.start(one, 0).has_value());
    CHECK_FALSE(end.rollback.start(two, 2).has_value());
    REQUIRE(end.rollback.start(two, 1).has_value());
    REQUIRE(end.script.started.has_value());
    CHECK(end.script.started->players == 2);
    CHECK(end.script.started->local == 1);
    CHECK(end.script.started->input_delay == 3);
    // The starting state is saved first, as frame 0.
    REQUIRE(end.script.saved.size() == 1);
    CHECK(end.script.saved[0].first == 0);
    CHECK(end.script.saved[0].second == Rollback::checksum(std::vector<std::byte>(4, std::byte{0})));
}

TEST_CASE("Rollback plays what the backend asks, going back to a saved state") {
    End end;
    const std::vector<PeerId> peers{0, 7};
    REQUIRE(end.rollback.start(peers, 0).has_value());

    end.script.next = {advance(0, 1, 0), advance(1, 1, 0)};
    const std::vector<std::byte> mine{std::byte{1}};
    CHECK(end.rollback.step(mine));
    CHECK(end.game.value == 1010);
    REQUIRE(end.script.local_inputs.size() == 1);
    CHECK(end.script.local_inputs[0] == mine);

    // Player 2 pressed 2 at frame 1: back to the state at frame 1, then frames 1 and 2.
    end.script.next = {Request{.kind = Request::Kind::Load, .frame = 1}, advance(1, 1, 2, true),
                       advance(2, 1, 2)};
    CHECK(end.rollback.step(mine));
    CHECK(end.game.value == 101212);
    CHECK(end.game.replays == std::vector<bool>{false, false, true, false});
    CHECK(end.game.frames == std::vector<std::uint32_t>{0, 1, 1, 2});
    // Saved: 0, 1, 2, then 2 again after going back, and 3.
    REQUIRE(end.script.saved.size() == 5);
    CHECK(end.script.saved[3].first == 2);
    CHECK(end.script.saved[4].first == 3);
    CHECK(end.rollback.frame() == 3);
}

TEST_CASE("Rollback sends to every other player, and reads only their messages") {
    End end;
    const std::vector<PeerId> peers{4, 0, 9};
    REQUIRE(end.rollback.start(peers, 1).has_value());
    end.script.next = {advance(0, 0, 0)};
    end.rollback.step({});
    CHECK(end.script.written == std::vector<std::uint8_t>{0, 2});
    REQUIRE(end.wire.sent.size() == 2);
    CHECK(end.wire.sent[0].first == 4);
    CHECK(end.wire.sent[0].second.channel == Rollback::k_channel);
    CHECK(end.wire.sent[0].second.delivery == Delivery::Unreliable);
    CHECK(end.wire.sent[1].first == 9);

    const std::vector<std::byte> data{std::byte{'X'}};
    end.wire.inbox = {
        Event{.kind = Event::Kind::Connected, .peer = 9},
        Event{.kind = Event::Kind::Received, .peer = 9, .channel = Rollback::k_channel, .data = data},
        Event{.kind = Event::Kind::Received, .peer = 9, .channel = 0, .data = data},
        Event{.kind = Event::Kind::Received, .peer = 3, .channel = Rollback::k_channel, .data = data},
        Event{.kind = Event::Kind::Received, .peer = 4, .channel = Rollback::k_channel, .data = data}};
    end.network.update();
    end.rollback.update();
    REQUIRE(end.script.read.size() == 2);
    CHECK(end.script.read[0].first == 2);
    CHECK(end.script.read[1].first == 0);
    CHECK_FALSE(end.rollback.disconnected());

    end.wire.inbox = {Event{.kind = Event::Kind::Disconnected, .peer = 4}};
    end.network.update();
    end.rollback.update();
    CHECK(end.rollback.disconnected());
}

TEST_CASE("Rollback skips a step now and then when it runs ahead of the others") {
    End end;
    const std::vector<PeerId> peers{0, 7};
    REQUIRE(end.rollback.start(peers, 0).has_value());
    end.script.ahead = 3.0f;
    int played = 0;
    for (std::uint32_t frame = 0; frame < 30; ++frame) {
        end.script.next = {advance(static_cast<std::uint32_t>(played), 0, 0)};
        if (end.rollback.step({})) {
            ++played;
        } else {
            end.script.next.clear();
        }
    }
    CHECK(end.rollback.stats().paced == 5);
    CHECK(played == 25);
    // It still sends while it waits, so the others hear from it.
    CHECK(end.wire.sent.size() == 30);
}
