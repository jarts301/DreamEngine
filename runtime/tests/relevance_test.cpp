// Which entities a host sends each guest (ADR 0135): the runtime's side, with a backend that
// records each guest's filter. The snapshot backend's tests check what it does with them.

#include "dream/core/config.h"
#include "dream/runtime/network.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/world.h"

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using namespace dream::net_replication;
using runtime::Relevance;
using runtime::Replicated;
using runtime::Replication;
using runtime::Transform;

namespace {

// A host that guests 2, 3 and 4 connect to at once; what it sends goes nowhere.
class GuestsTransport final : public TransportBackend {
public:
    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        return core::Error{core::ErrorCode::NotFound, "Only hosts"};
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId /*peer*/, std::uint8_t /*channel*/, Delivery /*delivery*/,
                            std::span<const std::byte> /*data*/) override {
        return {};
    }
    void disconnect(PeerId /*peer*/) override {}
    void poll(std::vector<Event>& events) override {
        if (!m_connected) {
            m_connected = true;
            for (const PeerId peer : {2u, 3u, 4u}) {
                events.push_back(Event{.kind = Event::Kind::Connected, .peer = peer});
            }
        }
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 0;
    }
    void close() override {}

private:
    bool m_connected = false;
};

// What the host asked to send each guest.
struct Sent {
    std::map<std::uint32_t, std::vector<Relevant>> filters;
    std::map<std::uint32_t, std::size_t> budgets;
    int whole = 0;
};

class RecordingBackend final : public ReplicationBackend {
public:
    RecordingBackend(Sent& sent, bool filters) : m_sent(sent), m_filters(filters) {}

    bool available() const override {
        return true;
    }
    void host_add_state(const WorldState& /*state*/, std::uint16_t /*tick_rate*/) override {}
    void host_write_state(std::uint32_t /*peer*/, std::vector<std::byte>& message) override {
        ++m_sent.whole;
        message.assign(1, std::byte{1});
    }
    bool host_filters() const override {
        return m_filters;
    }
    void host_write_filtered_state(std::uint32_t peer, const PeerFilter& filter,
                                   std::vector<std::byte>& message) override {
        m_sent.filters[peer].assign(filter.entities.begin(), filter.entities.end());
        m_sent.budgets[peer] = filter.byte_budget;
        message.assign(1, std::byte{1});
    }
    void host_read(std::uint32_t /*peer*/, std::span<const std::byte> /*message*/,
                   std::vector<Input>& /*inputs*/) override {}
    void host_applied(std::uint32_t /*peer*/, std::uint32_t /*input_tick*/) override {}
    void host_remove_peer(std::uint32_t /*peer*/) override {}
    void host_restart() override {}
    bool guest_read(std::span<const std::byte> /*message*/) override {
        return false;
    }
    const GuestView* guest_view() const override {
        return nullptr;
    }
    bool guest_sample(double /*tick*/, Sample& /*sample*/) const override {
        return false;
    }
    void guest_write_input(const Input& /*input*/, std::vector<std::byte>& message) override {
        message.clear();
    }
    std::span<const Input> guest_pending_inputs() const override {
        return {};
    }
    void guest_restart() override {}
    Stats stats() const override {
        return {};
    }

private:
    Sent& m_sent;
    bool m_filters;
};

struct Host {
    Sent sent;
    runtime::Network network;
    Replication replication;
    runtime::World world;

    explicit Host(const std::string& toml = "", bool filters = true) {
        const core::Config config =
            core::Config::parse("[replication]\nsend_rate = 60\nnear_distance = 10\n" + toml +
                                "\n[network.reconnect]\nenabled = false\n")
                .value();
        REQUIRE(network.initialize(config, std::make_unique<GuestsTransport>()).has_value());
        REQUIRE(replication
                    .initialize(config, std::make_unique<RecordingBackend>(sent, filters), network)
                    .has_value());
        REQUIRE(network.host({.port = 1}).has_value());
        replication.start_host(60);
        network.update();
        REQUIRE(network.peers().size() == 3);
    }

    runtime::Entity add(std::uint32_t id, core::Vec3 at, std::optional<Relevance> relevance = {},
                        std::uint32_t owner = 0) {
        const runtime::Entity entity = world.create_entity();
        world.registry().emplace<Replicated>(entity, Replicated{.id = id, .owner = owner});
        world.registry().get<Transform>(entity).position = at;
        if (relevance.has_value()) {
            world.registry().emplace<Relevance>(entity, *relevance);
        }
        return entity;
    }

    void send() {
        replication.host_send_state(world);
    }

    // The entities sent to `peer`, by id.
    std::vector<std::uint32_t> ids(std::uint32_t peer) {
        std::vector<std::uint32_t> result;
        for (const Relevant& relevant : sent.filters[peer]) {
            result.push_back(relevant.id);
        }
        return result;
    }

    float priority(std::uint32_t peer, std::uint32_t id) {
        for (const Relevant& relevant : sent.filters[peer]) {
            if (relevant.id == id) {
                return relevant.priority;
            }
        }
        FAIL("Not sent");
        return 0.0f;
    }
};

using Ids = std::vector<std::uint32_t>;

} // namespace

TEST_CASE("Relevance's settings are read, and wrong ones refused") {
    const auto settings = Replication::read_settings(
        core::Config::parse(
            "[replication]\nrelevance = \"near\"\nnear_distance = 25\nbytes_per_second = 4000\n")
            .value());
    REQUIRE(settings.has_value());
    CHECK(settings.value().relevance == Relevance::Rule::Near);
    CHECK(settings.value().near_distance == 25.0);
    CHECK(settings.value().bytes_per_second == 4000.0);
    for (const char* wrong :
         {"relevance = \"far\"", "relevance = 3", "near_distance = 0", "bytes_per_second = -1"}) {
        CAPTURE(wrong);
        CHECK_FALSE(Replication::read_settings(
                        core::Config::parse(std::string("[replication]\n") + wrong + "\n").value())
                        .has_value());
    }
}

TEST_CASE("Without relevance, every guest is sent the whole state") {
    Host host;
    host.add(1, {});
    host.send();
    CHECK(host.sent.whole == 3);
    CHECK(host.sent.filters.empty());
}

TEST_CASE("Each guest is sent only the entities its rules let it see") {
    Host host;
    host.add(1, {}); // Everyone.
    host.add(2, {}, Relevance{.rule = Relevance::Rule::Owner}, 3);
    host.add(3, {}, Relevance{.rule = Relevance::Rule::Team, .team = 7});
    host.add(4, {}, Relevance{.rule = Relevance::Rule::Game});
    // Near: guest 3 owns entity 6, 5 m from it; guest 4 sees from 100 m away.
    host.add(5, {100.0f, 0.0f, 0.0f}, Relevance{.rule = Relevance::Rule::Near});
    host.add(6, {95.0f, 0.0f, 0.0f}, {}, 3);
    // Seen from farther than the grid's cells go.
    host.add(7, {100.0f, 0.0f, 0.0f}, Relevance{.rule = Relevance::Rule::Near, .distance = 200.0f});
    // A team nobody is on, and a Game rule's entity before the game says.
    host.add(8, {}, Relevance{.rule = Relevance::Rule::Team, .team = 9});
    host.replication.set_team(2, 7);
    host.replication.set_viewpoint(4, core::Vec3{});
    host.replication.is_relevant = [](const runtime::World& world, runtime::Entity entity,
                                      PeerId peer) {
        return world.registry().get<Replicated>(entity).id == 4 && peer == 4;
    };
    host.send();

    CHECK(host.ids(2) == Ids{1, 3, 6});
    CHECK(host.ids(3) == Ids{1, 2, 5, 6, 7});
    CHECK(host.ids(4) == Ids{1, 4, 6, 7});
    // A guest's own go first, always.
    CHECK(std::isinf(host.priority(3, 2)));
    CHECK(std::isinf(host.priority(3, 6)));
    CHECK(host.replication.stats().hidden == 3 * 8 - 12);

    // Teams change, and viewpoints go.
    host.replication.set_team(2, 0);
    host.replication.set_team(4, 7);
    host.replication.set_viewpoint(4, std::nullopt);
    host.send();
    CHECK(host.ids(2) == Ids{1, 6});
    CHECK(host.ids(4) == Ids{1, 3, 4, 6});
}

TEST_CASE("relevance = \"near\" applies to entities without a Relevance") {
    Host host("relevance = \"near\"");
    host.add(1, {50.0f, 0.0f, 0.0f});
    host.add(2, {0.0f, 0.0f, 3.0f});
    host.add(3, {50.0f, 0.0f, 0.0f}, Relevance{});
    host.replication.set_viewpoint(2, core::Vec3{});
    host.send();
    CHECK(host.ids(2) == Ids{2, 3});
    CHECK(host.ids(3) == Ids{3});
}

TEST_CASE("With a budget, each guest's nearer entities matter more") {
    // 600 bytes a second at 60 states a second.
    Host host("bytes_per_second = 600");
    host.add(1, {5.0f, 0.0f, 0.0f});
    host.add(2, {50.0f, 0.0f, 0.0f});
    host.add(3, {50.0f, 0.0f, 0.0f}, Relevance{.priority = 20.0f});
    host.replication.set_viewpoint(2, core::Vec3{});
    host.send();
    CHECK(host.sent.budgets[2] == 10);
    CHECK(host.ids(2) == Ids{1, 2, 3});
    CHECK(host.priority(2, 1) > host.priority(2, 2));
    CHECK(host.priority(2, 3) > host.priority(2, 1));
    // A guest seeing from nowhere has them as they are.
    CHECK(host.priority(3, 1) == host.priority(3, 2));
}

TEST_CASE("A backend that can't filter is sent nothing, rather than what guests may not see") {
    Host host("", false);
    host.add(1, {}, Relevance{.rule = Relevance::Rule::Owner});
    host.send();
    CHECK(host.sent.whole == 0);
    CHECK(host.sent.filters.empty());
}
