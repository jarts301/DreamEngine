#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace dream::net_replication {

// Keeping players' worlds in sync (ADR 0115). The host's world is the true one: a backend turns its
// states into messages for each guest, and a guest's inputs into messages for the host. It knows
// nothing of entities or components: the runtime's Replication reads them into the states below,
// and writes them back.

// One component's value, as the runtime's Replication wrote it. Equal bytes mean an equal value.
struct ComponentState {
    std::uint16_t type = 0;
    std::vector<std::byte> data;

    bool operator==(const ComponentState&) const = default;
};

// One replicated entity. Ids are the host's; 0 is never one.
struct EntityState {
    std::uint32_t id = 0;
    // The peer that controls it, as the host numbers its peers (net_transport::PeerId); 0 for the
    // host.
    std::uint32_t owner = 0;
    // The owner's number for an entity it made before the host did, so it can match the two.
    std::uint32_t spawn_key = 0;
    // The game's own number for what to make of it when a guest first sees it.
    std::uint16_t kind = 0;
    // Sorted by type, each type once.
    std::vector<ComponentState> components;

    bool operator==(const EntityState&) const = default;
};

// The host's world at one of its fixed steps.
struct WorldState {
    std::uint32_t tick = 0;
    // Grows when the host starts its world again, as for a new round: guests then jump to the new
    // world rather than move to it.
    std::uint32_t epoch = 0;
    // Sorted by id.
    std::vector<EntityState> entities;
};

// What a guest did in one of its fixed steps, in the game's own bytes.
struct Input {
    std::uint32_t tick = 0;
    std::vector<std::byte> data;
};

// The newest state a guest has, and what the host said with it.
struct GuestView {
    WorldState state;
    // This guest's peer id, as the host numbers it: the owner of the entities it controls.
    std::uint32_t you = 0;
    // The newest of this guest's inputs the host had used when it made the state.
    std::uint32_t last_input = 0;
    // The host's fixed steps a second.
    std::uint16_t tick_rate = 60;
};

// Two states around a moment, and how far between them it is, from 0 to 1.
struct Sample {
    const WorldState* from = nullptr;
    const WorldState* to = nullptr;
    float alpha = 0.0f;
};

struct Stats {
    std::uint64_t states_sent = 0;
    std::uint64_t state_bytes_sent = 0;
    std::uint64_t states_received = 0;
    // States a guest couldn't read, because the one they were made against was gone.
    std::uint64_t states_dropped = 0;
    std::uint64_t inputs_received = 0;
    // Inputs the host never got, from any copy.
    std::uint64_t inputs_lost = 0;
    // Changes to an entity a filtered state left for a later one, as its guest's budget was spent.
    std::uint64_t changes_deferred = 0;
};

// An entity a guest may see (ADR 0135), and how much its changes matter next to the others'.
struct Relevant {
    std::uint32_t id = 0;
    // When a guest's budget runs short, larger goes first. Infinity is always sent.
    float priority = 1.0f;
};

// Which of the host's entities go to one guest, and how many bytes of their changes a state may
// carry.
struct PeerFilter {
    // Sorted by id. The state's entities not listed are left out, and removed on the guest.
    std::span<const Relevant> entities;
    // 0 for no limit. Changes left out wait, as the guest last had them, and their entities go
    // first in later states.
    std::size_t byte_budget = 0;
};

class ReplicationBackend {
public:
    static constexpr const char* k_module_interface = "net_replication";

    virtual ~ReplicationBackend() = default;

    [[nodiscard]] virtual bool available() const = 0;

    // The host.

    // Keeps the host's newest state, to send and to make later ones against.
    virtual void host_add_state(const WorldState& state, std::uint16_t tick_rate) = 0;
    // Writes the newest state for `peer`, as little of it as the state the peer has confirmed
    // allows.
    virtual void host_write_state(std::uint32_t peer, std::vector<std::byte>& message) = 0;
    // Whether host_write_filtered_state leaves out what its filter doesn't list. The runtime
    // gives no game's relevance to a backend that doesn't (ADR 0135).
    [[nodiscard]] virtual bool host_filters() const {
        return false;
    }
    // The same, with only what `filter` lets `peer` see. The guest's state is then this filter's
    // view of the host's, kept for each guest apart.
    virtual void host_write_filtered_state(std::uint32_t peer, const PeerFilter& filter,
                                           std::vector<std::byte>& message) {
        (void)peer;
        (void)filter;
        message.clear();
    }
    // Reads a message from `peer`, and adds the inputs the host hasn't had yet to `inputs`, oldest
    // first.
    virtual void host_read(std::uint32_t peer, std::span<const std::byte> message,
                           std::vector<Input>& inputs) = 0;
    // The host's game has used `peer`'s inputs up to `input_tick`: later states say so, and the
    // guest applies again only those after it.
    virtual void host_applied(std::uint32_t peer, std::uint32_t input_tick) = 0;
    virtual void host_remove_peer(std::uint32_t peer) = 0;
    // Forgets every state: the next goes whole to every guest, in a new epoch.
    virtual void host_restart() = 0;

    // A guest.

    // Reads a message from the host. True when it brought a state newer than any before.
    virtual bool guest_read(std::span<const std::byte> message) = 0;
    // Null until a state has come.
    [[nodiscard]] virtual const GuestView* guest_view() const = 0;
    // The states around `tick`, a moment in the host's fixed steps, which may fall between two.
    // False until a state has come. Before the oldest kept, or after the newest, both are it.
    [[nodiscard]] virtual bool guest_sample(double tick, Sample& sample) const = 0;
    // Keeps an input of this guest's, and writes a message for the host with it, the ones before
    // it the host may have missed, and the newest state received.
    virtual void guest_write_input(const Input& input, std::vector<std::byte>& message) = 0;
    // This guest's inputs that the newest state doesn't include, oldest first.
    [[nodiscard]] virtual std::span<const Input> guest_pending_inputs() const = 0;
    virtual void guest_restart() = 0;

    [[nodiscard]] virtual Stats stats() const = 0;
};

} // namespace dream::net_replication
