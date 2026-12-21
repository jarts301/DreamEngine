#include "dream/core/config.h"
#include "dream/runtime/network.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/world.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using namespace dream::net_replication;
using runtime::Replicated;
using runtime::Replication;
using runtime::Transform;

namespace {

// Two ends of a network in memory: the host is peer 1 to the guest, and the guest peer 2 to the
// host.
struct Wires {
    std::deque<Event> to_host;
    std::deque<Event> to_guest;
};

class WireTransport final : public TransportBackend {
public:
    WireTransport(Wires& wires, bool host) : m_wires(wires), m_host(host) {}

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        m_wires.to_guest.push_back(Event{.kind = Event::Kind::Connected, .peer = 1});
        m_wires.to_host.push_back(Event{.kind = Event::Kind::Connected, .peer = 2});
        return PeerId{1};
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId /*peer*/, std::uint8_t channel, Delivery delivery,
                            std::span<const std::byte> data) override {
        (m_host ? m_wires.to_guest : m_wires.to_host)
            .push_back(Event{.kind = Event::Kind::Received,
                             .peer = m_host ? PeerId{1} : PeerId{2},
                             .channel = channel,
                             .delivery = delivery,
                             .data = {data.begin(), data.end()}});
        return {};
    }
    void disconnect(PeerId /*peer*/) override {}
    void poll(std::vector<Event>& events) override {
        std::deque<Event>& inbox = m_host ? m_wires.to_host : m_wires.to_guest;
        for (Event& event : inbox) {
            events.push_back(std::move(event));
        }
        inbox.clear();
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 0;
    }
    void close() override {}

private:
    Wires& m_wires;
    bool m_host;
};

// Passes states and inputs whole, by number, through a store both ends share: what is tested here
// is the runtime's side, not the snapshot backend's.
struct Store {
    std::vector<GuestView> states;
    std::vector<Input> inputs;
    std::uint32_t host_read_input = 0;
    // Inputs the host has used are acknowledged by its next state.
    std::uint32_t host_last_input = 0;
};

std::vector<std::byte> number_message(std::size_t index) {
    std::vector<std::byte> message(sizeof(index));
    std::memcpy(message.data(), &index, sizeof(index));
    return message;
}

std::optional<std::size_t> message_number(std::span<const std::byte> message) {
    std::size_t index = 0;
    if (message.size() != sizeof(index)) {
        return std::nullopt;
    }
    std::memcpy(&index, message.data(), sizeof(index));
    return index;
}

class PassBackend final : public ReplicationBackend {
public:
    explicit PassBackend(Store& store) : m_store(store) {}

    bool available() const override {
        return true;
    }
    void host_add_state(const WorldState& state, std::uint16_t tick_rate) override {
        m_state = state;
        m_state.epoch = m_epoch;
        m_tick_rate = tick_rate;
    }
    void host_write_state(std::uint32_t peer, std::vector<std::byte>& message) override {
        m_store.states.push_back(GuestView{.state = m_state,
                                           .you = peer,
                                           .last_input = m_store.host_last_input,
                                           .tick_rate = m_tick_rate});
        message = number_message(m_store.states.size() - 1);
    }
    // Sends the state with only the entities the filter lists.
    bool host_filters() const override {
        return true;
    }
    void host_write_filtered_state(std::uint32_t peer, const PeerFilter& filter,
                                   std::vector<std::byte>& message) override {
        WorldState seen = m_state;
        std::erase_if(seen.entities, [&](const EntityState& entity) {
            return std::ranges::find(filter.entities, entity.id, &Relevant::id) ==
                   filter.entities.end();
        });
        m_store.states.push_back(GuestView{.state = std::move(seen),
                                           .you = peer,
                                           .last_input = m_store.host_last_input,
                                           .tick_rate = m_tick_rate});
        message = number_message(m_store.states.size() - 1);
    }
    void host_read(std::uint32_t /*peer*/, std::span<const std::byte> message,
                   std::vector<Input>& inputs) override {
        if (const std::optional<std::size_t> index = message_number(message)) {
            const Input& input = m_store.inputs.at(*index);
            if (input.tick > m_store.host_read_input) {
                inputs.push_back(input);
                m_store.host_read_input = input.tick;
            }
        }
    }
    void host_applied(std::uint32_t /*peer*/, std::uint32_t input_tick) override {
        m_store.host_last_input = std::max(m_store.host_last_input, input_tick);
    }
    void host_remove_peer(std::uint32_t /*peer*/) override {}
    void host_restart() override {
        ++m_epoch;
    }
    bool guest_read(std::span<const std::byte> message) override {
        const std::optional<std::size_t> index = message_number(message);
        if (!index.has_value()) {
            return false;
        }
        const GuestView& view = m_store.states.at(*index);
        m_states.insert_or_assign(view.state.tick, view.state);
        if (m_view.has_value() && view.state.tick <= m_view->state.tick) {
            return false;
        }
        m_view = view;
        std::erase_if(m_pending, [&](const Input& input) { return input.tick <= view.last_input; });
        return true;
    }
    const GuestView* guest_view() const override {
        return m_view.has_value() ? &*m_view : nullptr;
    }
    bool guest_sample(double tick, Sample& sample) const override {
        if (m_states.empty()) {
            return false;
        }
        const auto after = m_states.lower_bound(static_cast<std::uint32_t>(std::max(0.0, std::ceil(tick))));
        if (after == m_states.end()) {
            sample = Sample{&m_states.rbegin()->second, &m_states.rbegin()->second, 1.0f};
        } else if (after == m_states.begin()) {
            sample = Sample{&after->second, &after->second, 1.0f};
        } else {
            const auto before = std::prev(after);
            sample = Sample{&before->second, &after->second,
                            static_cast<float>((tick - before->first) /
                                               static_cast<double>(after->first - before->first))};
        }
        return true;
    }
    void guest_write_input(const Input& input, std::vector<std::byte>& message) override {
        m_pending.push_back(input);
        m_store.inputs.push_back(input);
        message = number_message(m_store.inputs.size() - 1);
    }
    std::span<const Input> guest_pending_inputs() const override {
        return m_pending;
    }
    void guest_restart() override {
        m_states.clear();
        m_view.reset();
        m_pending.clear();
    }
    Stats stats() const override {
        return {};
    }

private:
    Store& m_store;
    WorldState m_state;
    std::uint32_t m_epoch = 1;
    std::uint16_t m_tick_rate = 60;
    std::map<std::uint32_t, WorldState> m_states;
    std::optional<GuestView> m_view;
    std::vector<Input> m_pending;
};

// What a guest's input does: 'S' makes an entity, with the key in the third byte, and moves the
// controlled ones by the second; 'M' only moves them.
constexpr std::byte k_spawn{'S'};
constexpr std::byte k_move{'M'};

std::vector<std::byte> input(std::byte action, int step, std::uint32_t key = 0) {
    return {action, static_cast<std::byte>(step), static_cast<std::byte>(key)};
}

struct Match {
    Wires wires;
    Store store;
    runtime::Network host_network;
    runtime::Network guest_network;
    Replication host;
    Replication guest;
    runtime::World host_world;
    runtime::World guest_world;
    // How far the host moves an entity for each step of input; the guest believes 1.
    float host_step = 1.0f;
    bool host_refuses = false;

    explicit Match(const std::string& toml = "[replication]\nsend_rate = 60\ndelay_ms = 0\n") {
        // These check what is above the network: its connections are the transport's own.
        const core::Config config =
            core::Config::parse(std::string(toml) + "\n[network.reconnect]\nenabled = false\n").value();
        REQUIRE(host_network.initialize(config, std::make_unique<WireTransport>(wires, true))
                    .has_value());
        REQUIRE(guest_network.initialize(config, std::make_unique<WireTransport>(wires, false))
                    .has_value());
        REQUIRE(host.initialize(config, std::make_unique<PassBackend>(store), host_network)
                    .has_value());
        REQUIRE(guest.initialize(config, std::make_unique<PassBackend>(store), guest_network)
                    .has_value());
        REQUIRE(guest_network.connect({.address = "here", .port = 1}).has_value());
        host.start_host(60);
        guest.start_guest(1);
        host.on_input = [this](runtime::World& world, PeerId peer, std::span<const std::byte> data) {
            if (data.size() != 3) {
                return;
            }
            const float distance = static_cast<float>(data[1]) * host_step;
            if (data[0] == k_spawn && !host_refuses) {
                const runtime::Entity made = world.create_entity();
                world.registry().emplace<Replicated>(
                    made, Replicated{.owner = peer,
                                     .spawn_key = static_cast<std::uint32_t>(data[2]),
                                     .kind = 7});
            }
            for (const auto [entity, replicated, transform] :
                 world.registry().view<Replicated, Transform>().each()) {
                if (replicated.owner == peer) {
                    transform.position.x += distance;
                }
            }
        };
        guest.on_predict = [this](runtime::World& world, std::span<const std::byte> data,
                                  bool replaying) {
            if (data.size() != 3) {
                return;
            }
            if (data[0] == k_spawn && !replaying) {
                const runtime::Entity made = world.create_entity();
                guest.predict_spawn(world, made, static_cast<std::uint32_t>(data[2]), 7);
            }
            for (const auto [entity, replicated, transform] :
                 world.registry().view<Replicated, Transform>().each()) {
                if (guest.controls(world, entity)) {
                    transform.position.x += static_cast<float>(data[1]);
                }
            }
        };
        guest.on_spawn = [](runtime::World& world, runtime::Entity entity, std::uint16_t kind) {
            world.registry().emplace<runtime::Name>(entity, std::format("spawned {}", kind));
        };
    }

    // One fixed step on both ends, and one frame of `seconds`, everything delivered at once.
    void step(std::span<const std::byte> guest_input = {}, double seconds = 1.0 / 60.0) {
        guest.guest_step(guest_world, guest_input);
        host_network.update();
        host.update(host_world, seconds);
        host.host_apply_inputs(host_world);
        host.host_send_state(host_world);
        guest_network.update();
        guest.update(guest_world, seconds);
    }

    // A guest's input that makes an entity, with a key of its own.
    std::vector<std::byte> spawn(int step) {
        return input(k_spawn, step, guest.reserve_spawn_key());
    }

    [[nodiscard]] std::size_t count(const runtime::World& world) const {
        return world.registry().view<Replicated>().size();
    }

    [[nodiscard]] runtime::Entity only(const runtime::World& world) const {
        const auto view = world.registry().view<Replicated>();
        REQUIRE(view.size() == 1);
        return view.front();
    }
};

} // namespace

TEST_CASE("Replication's settings are read, and wrong ones refused") {
    const auto settings = Replication::read_settings(
        core::Config::parse("[replication]\nsend_rate = 20\ndelay_ms = 150\nsmoothing_ms = 50\n")
            .value());
    REQUIRE(settings.has_value());
    CHECK(settings.value().send_rate == 20.0);
    CHECK(settings.value().delay_seconds == doctest::Approx(0.15));
    CHECK(settings.value().smoothing_seconds == doctest::Approx(0.05));
    CHECK_FALSE(
        Replication::read_settings(core::Config::parse("[replication]\nsend_rate = 0\n").value())
            .has_value());
}

TEST_CASE("Entities a scene makes on both ends are numbered alike, by name") {
    runtime::World world;
    for (const char* name : {"crate_b", "crate_a", "crate_c"}) {
        const runtime::Entity entity = world.create_entity(name);
        world.registry().emplace<Replicated>(entity);
    }
    world.create_entity("not replicated");
    Replication::number_by_name(world);
    for (const auto [entity, replicated, name] :
         world.registry().view<Replicated, runtime::Name>().each()) {
        CHECK(replicated.id == static_cast<std::uint32_t>(name.value.back() - 'a' + 1));
    }
}

TEST_CASE("A guest gets the host's entities, moved between states, and loses the removed ones") {
    Match match("[replication]\nsend_rate = 60\ndelay_ms = 100\n");
    const runtime::Entity crate = match.host_world.create_entity();
    match.host_world.registry().emplace<Replicated>(crate, Replicated{.kind = 3});
    for (int i = 0; i < 30; ++i) {
        match.host_world.registry().get<Transform>(crate).position.x = static_cast<float>(i);
        match.step();
    }
    const runtime::Entity seen = match.only(match.guest_world);
    CHECK(match.guest_world.registry().get<runtime::Name>(seen).value == "spawned 3");
    // Six ticks behind the newest, at 60 a second.
    CHECK(match.guest_world.registry().get<Transform>(seen).position.x ==
          doctest::Approx(23.0f).epsilon(0.05));

    match.host_world.destroy_entity(crate);
    for (int i = 0; i < 10; ++i) {
        match.step();
    }
    CHECK(match.count(match.guest_world) == 0);
}

TEST_CASE("A guest loses what it may no longer see, and gets it again when it may") {
    Match match;
    const runtime::Entity crate = match.host_world.create_entity();
    match.host_world.registry().emplace<Replicated>(crate, Replicated{.kind = 3});
    match.host_world.registry().emplace<runtime::Relevance>(
        crate, runtime::Relevance{.rule = runtime::Relevance::Rule::Team, .team = 1});
    match.host.set_team(2, 1);
    for (int i = 0; i < 5; ++i) {
        match.step();
    }
    CHECK(match.count(match.guest_world) == 1);

    match.host.set_team(2, 2);
    for (int i = 0; i < 5; ++i) {
        match.step();
    }
    CHECK(match.count(match.guest_world) == 0);
    CHECK(match.host.stats().hidden == 5);

    // Made again, as the first time.
    match.host.set_team(2, 1);
    match.host_world.registry().get<Transform>(crate).position.x = 4.0f;
    for (int i = 0; i < 5; ++i) {
        match.step();
    }
    const runtime::Entity seen = match.only(match.guest_world);
    CHECK(match.guest_world.registry().get<runtime::Name>(seen).value == "spawned 3");
    CHECK(match.guest_world.registry().get<Transform>(seen).position.x == 4.0f);
}

TEST_CASE("A guest moves what it controls at once, and takes the host's entity in place of its own") {
    Match match;
    match.step(match.spawn(1));
    // Made and moved at once, before the host has answered... and the host answers in the same
    // step here, so its own is taken over in place, without a second entity.
    REQUIRE(match.count(match.guest_world) == 1);
    const runtime::Entity mine = match.only(match.guest_world);
    CHECK(match.guest.stats().adopted == 1);
    CHECK(match.guest_world.registry().get<Replicated>(mine).id != 0);
    CHECK(match.guest.controls(match.guest_world, mine));
    for (int i = 0; i < 5; ++i) {
        match.step(input(k_move, 2));
    }
    CHECK(match.guest_world.registry().get<Transform>(mine).position.x == doctest::Approx(11.0f));
    CHECK(match.guest.stats().corrections == 0);
}

TEST_CASE("Inputs the host hasn't used yet are applied again after its state") {
    Match match;
    match.step(match.spawn(0));
    const runtime::Entity mine = match.only(match.guest_world);
    // Three inputs the host doesn't hear of until later.
    for (int i = 0; i < 3; ++i) {
        match.guest.guest_step(match.guest_world, input(k_move, 1));
    }
    CHECK(match.guest_world.registry().get<Transform>(mine).position.x == doctest::Approx(3.0f));
    // The host has used none of them yet: its state, at 0, is put back and they are applied
    // again, so nothing moves.
    match.host.host_send_state(match.host_world);
    match.guest_network.update();
    match.guest.update(match.guest_world, 1.0 / 60.0);
    CHECK(match.guest_world.registry().get<Transform>(mine).position.x == doctest::Approx(3.0f));
    CHECK(match.guest.stats().corrections == 0);
}

TEST_CASE("A correction to what a guest controls is hidden over the smoothing time") {
    Match match("[replication]\nsend_rate = 60\ndelay_ms = 0\nsmoothing_ms = 100\n");
    match.host_step = 2.0f;
    match.step(match.spawn(0));
    const runtime::Entity mine = match.only(match.guest_world);
    // The guest thinks 1, the host makes it 2.
    match.step(input(k_move, 1));
    CHECK(match.guest.stats().corrections == 1);
    const float shown = match.guest_world.registry().get<Transform>(mine).position.x;
    CHECK(shown > 1.0f);
    CHECK(shown < 2.0f);
    for (int i = 0; i < 60; ++i) {
        match.step();
    }
    CHECK(match.guest_world.registry().get<Transform>(mine).position.x ==
          doctest::Approx(2.0f).epsilon(0.001));
}

TEST_CASE("What a guest made that the host never did is removed once the host has used its input") {
    Match match;
    match.host_refuses = true;
    match.step(match.spawn(0));
    match.step();
    CHECK(match.count(match.guest_world) == 0);
    CHECK(match.guest.stats().refused == 1);
}

TEST_CASE("The host uses a guest's inputs no faster than its steps, and reports the rest") {
    Match match;
    int applied = 0;
    const auto apply = match.host.on_input;
    match.host.on_input = [&](runtime::World& world, PeerId peer, std::span<const std::byte> data) {
        ++applied;
        apply(world, peer, data);
    };
    std::vector<dream::anti_cheat::Report> reports;
    match.host.on_report = [&](const dream::anti_cheat::Report& report) {
        reports.push_back(report);
    };
    // A speed hack: three inputs for each of the host's steps.
    constexpr int k_steps = 300;
    for (int i = 0; i < k_steps; ++i) {
        match.guest.guest_step(match.guest_world, input(k_move, 1));
        match.guest.guest_step(match.guest_world, input(k_move, 1));
        match.step(input(k_move, 1));
    }
    // One a step, 2% more for a fast clock, and a second's catching up.
    CHECK(applied <= static_cast<int>(k_steps * 1.02) + 61);
    CHECK(applied >= k_steps - 1);
    CHECK(match.host.stats().inputs_dropped > 0);
    REQUIRE_FALSE(reports.empty());
    CHECK(reports[0].player == 2);
    CHECK(reports[0].kind == dream::anti_cheat::Kind::TooManyInputs);
    // Reported about once a second, not for each.
    CHECK(reports.size() <= 6);
}

TEST_CASE("A host that was stopped drops the inputs that waited for it, and blames no one") {
    Match match;
    double time = 0.0;
    match.host_network.set_clock([&time] { return time; });
    std::vector<dream::anti_cheat::Report> reports;
    match.host.on_report = [&](const dream::anti_cheat::Report& report) {
        reports.push_back(report);
    };
    for (int i = 0; i < 30; ++i) {
        time += 1.0 / 60.0;
        match.step(input(k_move, 1));
    }
    // The host's phone puts the game in the background for four seconds; its guest plays on.
    for (int i = 0; i < 240; ++i) {
        match.guest.guest_step(match.guest_world, input(k_move, 1));
    }
    time += 4.0;
    match.step(input(k_move, 1));
    CHECK(match.host_network.stalled_seconds() == doctest::Approx(4.0));
    for (int i = 0; i < 60; ++i) {
        time += 1.0 / 60.0;
        match.step(input(k_move, 1));
    }
    CHECK(match.host_network.stalled_seconds() == 0.0);
    CHECK(match.host.stats().inputs_dropped > 0);
    CHECK(reports.empty());
}

TEST_CASE("A guest whose inputs come late in a bunch is caught up at once") {
    Match match;
    int applied = 0;
    const auto apply = match.host.on_input;
    match.host.on_input = [&](runtime::World& world, PeerId peer, std::span<const std::byte> data) {
        ++applied;
        apply(world, peer, data);
    };
    for (int i = 0; i < 30; ++i) {
        match.step(input(k_move, 1));
    }
    // Ten steps whose inputs don't reach the host, then all of them together.
    for (int i = 0; i < 10; ++i) {
        match.guest.guest_step(match.guest_world, input(k_move, 1));
        match.host.host_apply_inputs(match.host_world);
        match.host.host_send_state(match.host_world);
    }
    // Eleven waiting: one for the step, and those beyond a twelfth of a second's at once.
    match.step(input(k_move, 1));
    CHECK(applied == 37);
    for (int i = 0; i < 10; ++i) {
        match.step(input(k_move, 1));
    }
    CHECK(applied == 47);
    CHECK(match.host.stats().inputs_dropped == 0);
}

TEST_CASE("The host reports inputs the game refused") {
    Match match;
    std::vector<dream::anti_cheat::Report> reports;
    match.host.on_report = [&](const dream::anti_cheat::Report& report) {
        reports.push_back(report);
    };
    match.host.reject_input(2, "a move through a wall");
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].kind == dream::anti_cheat::Kind::InvalidInput);
    CHECK(reports[0].detail == "a move through a wall");
    CHECK(match.host.stats().inputs_rejected == 1);
}
