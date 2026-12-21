#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/net_replication/net_replication.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_replication_snapshot(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::net_replication;

namespace {

std::unique_ptr<ReplicationBackend> make(const std::string& toml = "") {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_net_replication_snapshot(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse(toml).value();
    auto created =
        registry.create<ReplicationBackend>(std::vector<std::string>{"snapshot"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

std::vector<std::byte> bytes(std::initializer_list<int> values) {
    std::vector<std::byte> data;
    for (const int value : values) {
        data.push_back(static_cast<std::byte>(value));
    }
    return data;
}

EntityState entity(std::uint32_t id, int position, std::uint32_t owner = 0) {
    return EntityState{.id = id,
                       .owner = owner,
                       .kind = 3,
                       .components = {ComponentState{1, bytes({position})},
                                      ComponentState{2, bytes({7, 7, 7})}}};
}

WorldState state(std::uint32_t tick, std::vector<EntityState> entities) {
    return WorldState{.tick = tick, .entities = std::move(entities)};
}

// A host and one guest, peer 5 to the host, with what crosses between them in reach.
struct Pair {
    std::unique_ptr<ReplicationBackend> host = make();
    std::unique_ptr<ReplicationBackend> guest = make();
    std::vector<std::byte> message;
    std::vector<Input> inputs;
    std::uint32_t input_tick = 0;

    // The host's newest state, sent to the guest. Returns the message's size.
    std::size_t send(const WorldState& world, bool deliver = true) {
        host->host_add_state(world, 60);
        host->host_write_state(5, message);
        if (deliver) {
            guest->guest_read(message);
        }
        return message.size();
    }

    // An input from the guest, which also confirms its newest state.
    void input(std::vector<std::byte> data, bool deliver = true) {
        guest->guest_write_input(Input{++input_tick, std::move(data)}, message);
        if (deliver) {
            host->host_read(5, message, inputs);
        }
    }
};

} // namespace

TEST_CASE("A guest gets the host's state whole, then only what changed") {
    Pair pair;
    const std::size_t whole = pair.send(state(10, {entity(1, 0), entity(2, 0), entity(3, 0)}));
    REQUIRE(pair.guest->guest_view() != nullptr);
    CHECK(pair.guest->guest_view()->state.entities.size() == 3);
    CHECK(pair.guest->guest_view()->you == 5);
    CHECK(pair.guest->guest_view()->tick_rate == 60);

    // Until the guest confirms a state, each goes whole.
    CHECK(pair.send(state(12, {entity(1, 1), entity(2, 0), entity(3, 0)})) == whole);
    pair.input({});
    const std::size_t changed = pair.send(state(14, {entity(1, 2), entity(2, 0), entity(3, 0)}));
    CHECK(changed < whole / 2);
    const WorldState& seen = pair.guest->guest_view()->state;
    CHECK(seen.tick == 14);
    REQUIRE(seen.entities.size() == 3);
    CHECK(seen.entities[0] == entity(1, 2));
    CHECK(seen.entities[2] == entity(3, 0));

    // Removed and added entities, and a new owner.
    pair.input({});
    pair.send(state(16, {entity(1, 2), entity(3, 0, 5), entity(9, 4)}));
    const WorldState& next = pair.guest->guest_view()->state;
    REQUIRE(next.entities.size() == 3);
    CHECK(next.entities[0].id == 1);
    CHECK(next.entities[1] == entity(3, 0, 5));
    CHECK(next.entities[2] == entity(9, 4));
}

TEST_CASE("A state made against one the guest no longer has is dropped") {
    Pair pair;
    pair.send(state(10, {entity(1, 0)}));
    pair.input({});
    // Lost on the way.
    pair.send(state(12, {entity(1, 1)}), false);
    pair.guest->guest_restart();
    pair.guest->guest_read(pair.message);
    CHECK(pair.guest->guest_view() == nullptr);
    CHECK(pair.guest->stats().states_dropped == 1);
}

TEST_CASE("Old states are kept for showing the world between them, but don't replace newer ones") {
    Pair pair;
    pair.send(state(10, {entity(1, 0)}));
    std::vector<std::byte> late;
    pair.host->host_add_state(state(12, {entity(1, 2)}), 60);
    pair.host->host_write_state(5, late);
    pair.send(state(14, {entity(1, 4)}));
    CHECK_FALSE(pair.guest->guest_read(late));
    CHECK(pair.guest->guest_view()->state.tick == 14);

    Sample sample;
    REQUIRE(pair.guest->guest_sample(13.0, sample));
    CHECK(sample.from->tick == 12);
    CHECK(sample.to->tick == 14);
    CHECK(sample.alpha == doctest::Approx(0.5f));
    REQUIRE(pair.guest->guest_sample(5.0, sample));
    CHECK(sample.from->tick == 10);
    CHECK(sample.to->tick == 10);
    REQUIRE(pair.guest->guest_sample(20.0, sample));
    CHECK(sample.to->tick == 14);
    CHECK(sample.alpha == 1.0f);
}

TEST_CASE("Inputs reach the host once each, in order, though most messages are lost") {
    Pair pair;
    std::vector<int> got;
    for (int i = 1; i <= 40; ++i) {
        // Three in four messages lost.
        pair.input(bytes({i}), i % 4 == 0);
    }
    REQUIRE(pair.inputs.size() == 40);
    for (std::size_t i = 0; i < pair.inputs.size(); ++i) {
        CHECK(pair.inputs[i].tick == i + 1);
        CHECK(pair.inputs[i].data == bytes({static_cast<int>(i) + 1}));
    }
    CHECK(pair.host->stats().inputs_lost == 0);

    // Sent again, nothing is new.
    pair.host->host_read(5, pair.message, pair.inputs);
    CHECK(pair.inputs.size() == 40);
}

TEST_CASE("Inputs older than every copy are counted lost, and the rest still come") {
    Pair pair;
    for (int i = 1; i <= 30; ++i) {
        pair.input(bytes({i}), i == 30);
    }
    // 16 copies: inputs 15 to 30.
    REQUIRE(pair.inputs.size() == 16);
    CHECK(pair.inputs.front().tick == 15);
    CHECK(pair.host->stats().inputs_lost == 14);
}

TEST_CASE("A guest's pending inputs are those the host's newest state doesn't include") {
    Pair pair;
    for (int i = 1; i <= 5; ++i) {
        pair.input(bytes({i}));
    }
    CHECK(pair.guest->guest_pending_inputs().size() == 5);
    // Read, but not yet used by the host's game: still pending.
    pair.send(state(9, {entity(1, 0)}));
    CHECK(pair.guest->guest_view()->last_input == 0);
    CHECK(pair.guest->guest_pending_inputs().size() == 5);
    // Used up to 4, and the host can't claim more than it has read.
    pair.host->host_applied(5, 4);
    pair.host->host_applied(5, 99);
    pair.send(state(10, {entity(1, 0)}));
    CHECK(pair.guest->guest_view()->last_input == 5);
    CHECK(pair.guest->guest_pending_inputs().empty());
    pair.input(bytes({6}), false);
    pair.input(bytes({7}), false);
    REQUIRE(pair.guest->guest_pending_inputs().size() == 2);
    CHECK(pair.guest->guest_pending_inputs()[0].tick == 6);
}

TEST_CASE("After the host starts again, the next state goes whole, in a new epoch") {
    Pair pair;
    pair.send(state(10, {entity(1, 0), entity(2, 0)}));
    pair.input({});
    const std::uint32_t epoch = pair.guest->guest_view()->state.epoch;
    pair.host->host_restart();
    pair.send(state(12, {entity(1, 0)}));
    const GuestView* view = pair.guest->guest_view();
    CHECK(view->state.epoch == epoch + 1);
    CHECK(view->state.entities.size() == 1);
    // The old epoch's states are gone, so the world isn't shown moving between the two.
    Sample sample;
    REQUIRE(pair.guest->guest_sample(11.0, sample));
    CHECK(sample.from->tick == 12);
}

TEST_CASE("Messages that are cut short, or aren't the backend's, change nothing") {
    Pair pair;
    pair.send(state(10, {entity(1, 0), entity(2, 3)}));
    pair.input({});
    pair.host->host_add_state(state(12, {entity(1, 5)}), 60);
    pair.host->host_write_state(5, pair.message);
    for (std::size_t size = 0; size < pair.message.size(); ++size) {
        CHECK_FALSE(pair.guest->guest_read(std::span(pair.message).first(size)));
    }
    CHECK_FALSE(pair.guest->guest_read(bytes({'X', 1, 2, 3})));
    CHECK(pair.guest->guest_view()->state.tick == 10);
    std::vector<Input> inputs;
    pair.host->host_read(5, bytes({'I', 1, 0, 0, 200, 1, 10}), inputs);
    CHECK(inputs.empty());
}

TEST_CASE("Settings out of range are refused") {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_net_replication_snapshot(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse("[replication]\nhistory = 1\n").value();
    CHECK_FALSE(
        registry.create<ReplicationBackend>(std::vector<std::string>{"snapshot"}, config)
            .has_value());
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

TEST_CASE("The snapshot backend survives broken and hostile messages") {
    Pair pair;
    pair.send(state(10, {entity(1, 0), entity(2, 0), entity(3, 0, 5)}));
    const std::vector<std::byte> whole = pair.message;
    pair.input({std::byte{1}, std::byte{2}});
    const std::vector<std::byte> input = pair.message;
    pair.send(state(12, {entity(1, 1), entity(2, 0), entity(9, 4)}));
    const std::vector<std::byte> changed = pair.message;

    std::mt19937 random(121);
    for (int i = 0; i < 20'000; ++i) {
        pair.guest->guest_read(mutated(i % 2 == 0 ? whole : changed, random));
        pair.host->host_read(5, mutated(input, random), pair.inputs);
        if (pair.inputs.size() > 1000) {
            pair.inputs.clear();
        }
    }
    // Whatever got through, nothing grew without bound.
    if (const GuestView* view = pair.guest->guest_view()) {
        CHECK(view->state.entities.size() < 10'000);
    }
    CHECK(pair.guest->guest_pending_inputs().size() <= 512);
}

namespace {

// The host's newest state, sent to the guest as `relevant` lets it see it.
std::size_t send_filtered(Pair& pair, const WorldState& world,
                          const std::vector<Relevant>& relevant, std::size_t budget = 0) {
    pair.host->host_add_state(world, 60);
    pair.host->host_write_filtered_state(5, PeerFilter{.entities = relevant, .byte_budget = budget},
                                         pair.message);
    pair.guest->guest_read(pair.message);
    return pair.message.size();
}

// An entity whose bytes nothing else has, to look for in messages.
EntityState secret(std::uint32_t id) {
    return EntityState{
        .id = id, .kind = 4, .components = {ComponentState{1, bytes({90, 91, 92, 93})}}};
}

bool has_secret(std::span<const std::byte> message) {
    const std::vector<std::byte> needle = bytes({90, 91, 92, 93});
    return std::ranges::search(message, needle).begin() != message.end();
}

std::vector<std::uint32_t> ids(const WorldState& world) {
    std::vector<std::uint32_t> result;
    for (const EntityState& entity : world.entities) {
        result.push_back(entity.id);
    }
    return result;
}

} // namespace

TEST_CASE("A filter leaves out what a guest may not see, and sends it whole when it may again") {
    Pair pair;
    REQUIRE(pair.host->host_filters());
    send_filtered(pair, state(10, {entity(1, 0), secret(2), entity(3, 0)}), {{1}, {3}});
    CHECK_FALSE(has_secret(pair.message));
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1, 3});
    pair.input({});

    send_filtered(pair, state(12, {entity(1, 1), secret(2), entity(3, 0)}), {{1}, {3}});
    CHECK_FALSE(has_secret(pair.message));
    CHECK(pair.guest->guest_view()->state.entities[0] == entity(1, 1));
    pair.input({});

    // It may see it now: it comes whole, against the view the guest confirmed.
    send_filtered(pair, state(14, {entity(1, 1), secret(2), entity(3, 0)}), {{1}, {2}, {3}});
    CHECK(has_secret(pair.message));
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1, 2, 3});
    CHECK(pair.guest->guest_view()->state.entities[1] == secret(2));
    pair.input({});

    // And not again: it is removed on the guest.
    send_filtered(pair, state(16, {entity(1, 1), secret(2), entity(3, 0)}), {{1}});
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1});
    pair.input({});
    send_filtered(pair, state(18, {entity(1, 2), secret(2), entity(3, 1)}), {{1}, {3}});
    CHECK_FALSE(has_secret(pair.message));
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1, 3});
    CHECK(pair.guest->guest_view()->state.entities[1] == entity(3, 1));
}

TEST_CASE("A guest's budget goes to what matters most, and what waited goes next") {
    Pair pair;
    std::vector<EntityState> entities;
    for (std::uint32_t id = 1; id <= 4; ++id) {
        entities.push_back(entity(id, 0));
    }
    // Each fits whole at first; then one change fits a state, beside the guest's own.
    const std::vector<Relevant> relevant{
        {1, 4.0f}, {2, 1.0f}, {3, 1.0f}, {4, std::numeric_limits<float>::infinity()}};
    send_filtered(pair, state(10, entities), relevant);
    REQUIRE(pair.guest->guest_view()->state.entities.size() == 4);
    pair.input({});

    std::map<std::uint32_t, int> updates;
    for (int step = 1; step <= 12; ++step) {
        for (EntityState& one : entities) {
            one.components[0].data = bytes({step});
        }
        const auto tick = static_cast<std::uint32_t>(10 + step * 2);
        send_filtered(pair, state(tick, entities), relevant, 12);
        pair.input({});
        const WorldState& seen = pair.guest->guest_view()->state;
        REQUIRE(seen.entities.size() == 4);
        for (const EntityState& one : seen.entities) {
            if (one.components[0].data == bytes({step})) {
                ++updates[one.id];
            }
        }
    }
    // The guest's own each time; the rest by priority, the more important more often, but none
    // left waiting forever.
    CHECK(updates[4] == 12);
    CHECK(updates[1] > updates[2]);
    CHECK(updates[1] > updates[3]);
    CHECK(updates[2] >= 2);
    CHECK(updates[3] >= 2);
    CHECK(pair.host->stats().changes_deferred > 0);
}

TEST_CASE("A new entity that doesn't fit the budget comes in a later state") {
    Pair pair;
    send_filtered(pair, state(10, {entity(1, 0), entity(2, 0), entity(3, 0)}), {{1}, {2}, {3}}, 20);
    CHECK(pair.guest->guest_view()->state.entities.size() == 1);
    pair.input({});
    send_filtered(pair, state(12, {entity(1, 0), entity(2, 0), entity(3, 0)}), {{1}, {2}, {3}}, 20);
    pair.input({});
    send_filtered(pair, state(14, {entity(1, 0), entity(2, 0), entity(3, 0)}), {{1}, {2}, {3}}, 20);
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1, 2, 3});
}

TEST_CASE("Going from filtered states to whole ones, or back, starts the guest again whole") {
    Pair pair;
    send_filtered(pair, state(10, {entity(1, 0), entity(2, 0)}), {{1}});
    pair.input({});
    pair.send(state(12, {entity(1, 0), entity(2, 0)}));
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1, 2});
    pair.input({});
    send_filtered(pair, state(14, {entity(1, 1), entity(2, 0)}), {{1}});
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1});
    pair.input({});
    send_filtered(pair, state(16, {entity(1, 2), entity(2, 0)}), {{1}, {2}});
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{1, 2});

    // A new round starts every view again.
    pair.input({});
    pair.host->host_restart();
    send_filtered(pair, state(2, {entity(1, 0), entity(2, 0)}), {{2}});
    CHECK(ids(pair.guest->guest_view()->state) == std::vector<std::uint32_t>{2});
}
