#pragma once

#include "dream/anti_cheat/anti_cheat.h"
#include "dream/core/config.h"
#include "dream/core/math/fixed.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/net_replication/net_replication.h"
#include "dream/net_transport/net_transport.h"
#include "dream/runtime/world.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
class Network;
class Physics3D;

// Bytes for the network: numbers one after another, the low byte first, as every platform the
// engine runs on keeps them.
class NetWriter {
public:
    template <typename T>
        requires std::is_arithmetic_v<T> || std::is_enum_v<T>
    NetWriter& put(T value) {
        std::array<std::byte, sizeof(T)> raw{};
        std::memcpy(raw.data(), &value, sizeof(T));
        m_bytes.insert(m_bytes.end(), raw.begin(), raw.end());
        return *this;
    }
    NetWriter& put(core::Vec3 value) {
        return put(value.x).put(value.y).put(value.z);
    }
    NetWriter& put(core::Quat value) {
        return put(value.x).put(value.y).put(value.z).put(value.w);
    }
    NetWriter& put(core::Fixed value) {
        return put(value.raw());
    }
    [[nodiscard]] std::span<const std::byte> bytes() const {
        return m_bytes;
    }
    [[nodiscard]] std::vector<std::byte>& buffer() {
        return m_bytes;
    }

private:
    std::vector<std::byte> m_bytes;
};

// Reads what a NetWriter wrote. Reading past the end gives zeros and makes ok() false.
class NetReader {
public:
    explicit NetReader(std::span<const std::byte> bytes) : m_bytes(bytes) {}

    template <typename T>
        requires std::is_arithmetic_v<T> || std::is_enum_v<T>
    T get() {
        T value{};
        if (m_at + sizeof(T) > m_bytes.size()) {
            m_ok = false;
            return value;
        }
        std::memcpy(&value, m_bytes.data() + m_at, sizeof(T));
        m_at += sizeof(T);
        return value;
    }
    core::Vec3 vec3() {
        const auto x = get<float>();
        const auto y = get<float>();
        const auto z = get<float>();
        return core::Vec3{x, y, z};
    }
    core::Fixed fixed() {
        return core::Fixed::from_raw(get<std::int32_t>());
    }
    core::Quat quat() {
        core::Quat value;
        value.x = get<float>();
        value.y = get<float>();
        value.z = get<float>();
        value.w = get<float>();
        return value;
    }
    [[nodiscard]] bool ok() const {
        return m_ok;
    }
    [[nodiscard]] bool at_end() const {
        return m_at == m_bytes.size();
    }

private:
    std::span<const std::byte> m_bytes;
    std::size_t m_at = 0;
    bool m_ok = true;
};

// Marks an entity whose state the host sends to its guests (ADR 0115).
struct Replicated {
    // The host's number for it, the same on every guest; 0 until the host gives one. Entities a
    // scene makes on every end are numbered alike by Replication::number_by_name.
    std::uint32_t id = 0;
    // The peer that controls it, as the host numbers its peers; 0 for the host.
    std::uint32_t owner = 0;
    // The owner's number for it, when the owner made it before the host did.
    std::uint32_t spawn_key = 0;
    // The game's own number for what it is, given to on_spawn on guests.
    std::uint16_t kind = 0;
};

// Which guests a replicated entity is sent to (ADR 0135). The host sees everything, and a guest
// always gets the entities it owns. One that a guest may no longer see is removed from its world,
// and sent again, whole, when it may. Without a Relevance, an entity follows
// [replication] relevance.
struct Relevance {
    enum class Rule : std::uint8_t {
        // Every guest, as without relevance.
        Everyone,
        // Guests with a viewpoint within `distance`: an entity they own, or set_viewpoint's.
        Near,
        // Only the guest that owns it, as cards in a player's hand.
        Owner,
        // Only the guests set_team puts on `team`.
        Team,
        // The guests Replication::is_relevant says.
        Game,
    };
    Rule rule = Rule::Everyone;
    // Near: how far it is seen from, in meters; 0 for [replication] near_distance.
    float distance = 0.0f;
    // Team: the team that sees it, never 0.
    std::uint32_t team = 0;
    // How much its changes matter next to others' when a guest's bytes_per_second runs short.
    // Nearer entities matter more, and those waiting more the longer they wait.
    float priority = 1.0f;
};

struct ReplicationSettings {
    // States sent a second, at most the host's fixed steps a second.
    double send_rate = 30.0;
    // How far behind the newest state a guest shows the others' entities, so it has a state on
    // either side of the moment it shows.
    double delay_seconds = 0.1;
    // How long a guest takes to hide a correction to an entity it controls.
    double smoothing_seconds = 0.1;
    // A correction farther than this is a jump, not hidden.
    double snap_distance = 4.0;
    // The rule for entities without a Relevance: Everyone or Near (ADR 0135).
    Relevance::Rule relevance = Relevance::Rule::Everyone;
    // How far a Near entity is seen from, in meters, unless its Relevance says.
    double near_distance = 40.0;
    // Bytes of changes each guest may be sent a second; 0 for no limit. Those left out wait, as
    // the guest last had them, and go first in later states.
    double bytes_per_second = 0.0;
};

// Keeps guests' worlds in sync with the host's (ADR 0115):
//
//     [modules.windows]
//     net_replication = ["snapshot", "null"]
//
//     [replication]          # Optional.
//     send_rate = 30         # States a second.
//     delay_ms = 100         # How far behind the newest state guests show others' entities.
//     smoothing_ms = 100     # How long a guest takes to hide a correction to its own.
//     relevance = "everyone" # Or "near": who gets entities without a Relevance (ADR 0135).
//     near_distance = 40     # Meters a near entity is seen from.
//     bytes_per_second = 0   # Each guest's budget for changes; 0 for no limit.
//
// Entities with a Replicated component are sent, with each component registered by
// add_component; Transform is registered as type k_transform. The host's world is the true one.
// A guest shows the others' entities a little in the past, blended between two states, and moves
// the entities it controls at once, from its own inputs, through on_predict: when a state comes,
// they are put where the host had them, its inputs since are applied again, and the difference
// is hidden over smoothing_seconds.
//
// The host may send each guest only what it may see, by each entity's Relevance (ADR 0135), so a
// changed program can't show a player what is hidden from them, such as behind fog of war.
//
// Replication sends and reads its messages on channel k_channel, unreliably; the game's own
// messages go on the others.
//
//     The host, each fixed step:              A guest, each fixed step:
//       host_apply_inputs(world);               guest_step(world, my_input_bytes);
//       ...simulate...
//       host_send_state(world);
//     Each frame, on both, after Network::update:
//       update(world, frame_seconds);
class Replication {
public:
    enum class Role : std::uint8_t { None, Host, Guest };

    static constexpr std::uint8_t k_channel = 1;
    static constexpr std::uint16_t k_transform = 1;
    // Component types below this are the engine's.
    static constexpr std::uint16_t k_first_game_type = 16;

    struct Stats {
        net_replication::Stats backend;
        // Entities this guest made before the host did, matched with the host's.
        std::uint64_t adopted = 0;
        // Entities this guest made that the host never did.
        std::uint64_t refused = 0;
        // Times a state put an entity this guest controls more than a centimeter from where it
        // had it.
        std::uint64_t corrections = 0;
        // The farthest one, in meters.
        float largest_correction = 0.0f;
        // The host: guests' inputs dropped for coming faster than the game's steps (ADR 0121).
        std::uint64_t inputs_dropped = 0;
        // The host: guests' inputs the game refused, with reject_input.
        std::uint64_t inputs_rejected = 0;
        // The host: entities left out of a guest's state as it may not see them, counted once
        // for each guest in each state.
        std::uint64_t hidden = 0;
    };

    // Reads a component into bytes, and back; blend, optional, mixes two values `alpha` of the
    // way from the first to the second.
    template <typename T> struct ComponentCodec {
        void (*write)(const T& value, NetWriter& writer) = nullptr;
        bool (*read)(NetReader& reader, T& value) = nullptr;
        T (*blend)(const T& from, const T& to, float alpha) = nullptr;
    };

    Replication();
    ~Replication();

    Replication(const Replication&) = delete;
    Replication& operator=(const Replication&) = delete;

    [[nodiscard]] static core::Result<ReplicationSettings> read_settings(const core::Config& config);

    // Creates the project's net_replication backend, if it lists one, to send through `network`.
    [[nodiscard]] core::Result<void> initialize(App& app, Network& network);
    [[nodiscard]] core::Result<void>
    initialize(const core::Config& config,
               std::unique_ptr<net_replication::ReplicationBackend> backend, Network& network);

    [[nodiscard]] bool available() const;

    template <typename T> void add_component(std::uint16_t type, ComponentCodec<T> codec) {
        Codec erased;
        erased.write = [codec](const Registry& registry, Entity entity,
                               std::vector<std::byte>& bytes) {
            const T* value = registry.try_get<T>(entity);
            if (value == nullptr) {
                return false;
            }
            NetWriter writer;
            codec.write(*value, writer);
            bytes = std::move(writer.buffer());
            return true;
        };
        erased.read = [codec](Registry& registry, Entity entity, std::span<const std::byte> bytes) {
            NetReader reader(bytes);
            T value = registry.all_of<T>(entity) ? registry.get<T>(entity) : T{};
            if (codec.read(reader, value)) {
                registry.emplace_or_replace<T>(entity, value);
            }
        };
        if (codec.blend != nullptr) {
            erased.blend = [codec](Registry& registry, Entity entity, std::span<const std::byte> from,
                                   std::span<const std::byte> to, float alpha) {
                NetReader from_reader(from);
                NetReader to_reader(to);
                T a = registry.all_of<T>(entity) ? registry.get<T>(entity) : T{};
                T b = a;
                if (codec.read(from_reader, a) && codec.read(to_reader, b)) {
                    registry.emplace_or_replace<T>(entity, codec.blend(a, b, alpha));
                }
            };
        }
        add_codec(type, std::move(erased));
    }

    // Numbers the entities that have a Replicated id of 0 and a Name, from 1, in the order of
    // their names, so every end that loads the same scene numbers them alike.
    static void number_by_name(World& world);

    // Starts sending this world's state to every peer of the network, as the host.
    void start_host(std::uint16_t tick_rate);
    // Starts following the host's world, at `host`, the peer this end connected to.
    void start_guest(net_transport::PeerId host);
    // Stops either, and forgets the states and inputs it had.
    void stop();
    [[nodiscard]] Role role() const noexcept {
        return m_role;
    }

    // Each frame, after Network::update: reads the messages for replication, and on a guest,
    // moves and makes entities to match the host's.
    void update(World& world, double frame_seconds);

    // The host: gives each guest's next input to on_input, one a step as the guest made them,
    // or a few more when they have piled up. Call before simulating.
    void host_apply_inputs(World& world);
    // The host: numbers new entities and sends the state when one is due. Call after simulating,
    // with the Transforms where the step left them.
    void host_send_state(World& world);
    // The host: the world starts again, as for a new round. Guests jump to it.
    void host_restart();

    // The host: the team `peer` plays on, for Relevance::Rule::Team; 0, the default, is none.
    void set_team(net_transport::PeerId peer, std::uint32_t team);
    // The host: where `peer` sees from besides the entities it owns, as its camera, for
    // Relevance::Rule::Near and for priority; nullopt for none.
    void set_viewpoint(net_transport::PeerId peer, std::optional<core::Vec3> where);
    // The host: whether `peer` may see `entity`, for Relevance::Rule::Game. Without it, none
    // may.
    std::function<bool(const World& world, Entity entity, net_transport::PeerId peer)> is_relevant;
    // Whether nothing in `physics` is in the way from `from` to `to`, but `target`, for an
    // is_relevant that goes by line of sight. Start `from` outside every body, as at the eyes.
    [[nodiscard]] static bool in_sight(const Physics3D& physics, core::Vec3 from, core::Vec3 to,
                                       Entity target = k_no_entity);

    // A guest: applies this fixed step's input through on_predict, and sends it to the host.
    void guest_step(World& world, std::span<const std::byte> input);
    // A guest: a number for an entity it is about to make before the host does, to put in the
    // input that makes it.
    [[nodiscard]] std::uint32_t reserve_spawn_key() noexcept {
        return ++m_next_spawn_key;
    }
    // A guest: marks `entity`, made in on_predict, as the guest's own version of one the host
    // will make from the same input. It is moved by on_predict until the host's arrives, which
    // then takes its place, and removed if the host never makes one.
    void predict_spawn(World& world, Entity entity, std::uint32_t key, std::uint16_t kind);
    // A guest: whether it controls `entity`, so on_predict moves it.
    [[nodiscard]] bool controls(const World& world, Entity entity) const;
    // A guest: the host's number for this guest, or 0 before the first state.
    [[nodiscard]] std::uint32_t you() const;
    // A guest: the entity the host numbers `id`, or null.
    [[nodiscard]] Entity find(std::uint32_t id) const;

    // The host: an input from `peer`. Applies it to the world, as on_predict did on that guest.
    // Check it first: a guest may have been changed to cheat. Ignore what the game's rules don't
    // allow, and call reject_input (ADR 0121).
    std::function<void(World& world, net_transport::PeerId peer, std::span<const std::byte> input)>
        on_input;
    // A guest: applies one of its inputs to the entities it controls, for one fixed step. Called
    // again with `replaying` for inputs the host hadn't used, after a state put those entities
    // back where the host had them; make nothing new then.
    std::function<void(World& world, std::span<const std::byte> input, bool replaying)> on_predict;
    // A guest: the host made an entity, which now exists here with its Replicated component and
    // replicated components. Add what isn't replicated, such as its mesh.
    std::function<void(World& world, Entity entity, std::uint16_t kind)> on_spawn;

    // The host: the game refused an input from `peer`, as its rules don't allow it; reported to
    // on_report, for the runtime's AntiCheat.
    void reject_input(net_transport::PeerId peer, std::string_view detail);

    // The host: a guest broke a rule, at most about once a second for inputs that came too fast,
    // and each time for an input the game refused (ADR 0121).
    std::function<void(const anti_cheat::Report& report)> on_report;

    [[nodiscard]] Stats stats() const;
    [[nodiscard]] const ReplicationSettings& settings() const noexcept {
        return m_settings;
    }

private:
    struct Codec {
        std::function<bool(const Registry&, Entity, std::vector<std::byte>&)> write;
        std::function<void(Registry&, Entity, std::span<const std::byte>)> read;
        std::function<void(Registry&, Entity, std::span<const std::byte>, std::span<const std::byte>,
                           float)>
            blend;
    };

    void add_codec(std::uint16_t type, Codec codec);
    void read_messages();
    void guest_update(World& world, double frame_seconds);
    void apply(World& world, Entity entity, const net_replication::EntityState& state);
    void blend(World& world, Entity entity, const net_replication::EntityState* from,
               const net_replication::EntityState& to, float alpha);
    Entity make(World& world, const net_replication::EntityState& state);
    void reconcile(World& world);
    void forget(Entity entity);
    void show(World& world, Entity entity);
    // Whether a state's entities must be filtered for each guest.
    [[nodiscard]] bool uses_relevance(const World& world) const;
    void send_filtered(const World& world, const net_replication::WorldState& state,
                       std::uint32_t ticks_per_state);

    std::unique_ptr<net_replication::ReplicationBackend> m_backend;
    Network* m_network = nullptr;
    ReplicationSettings m_settings;
    std::map<std::uint16_t, Codec> m_codecs;
    Role m_role = Role::None;

    // The host.
    std::uint16_t m_tick_rate = 60;
    // More inputs waiting for a guest than an honest one sends: the oldest are dropped.
    [[nodiscard]] std::size_t most_queued_inputs() const;
    std::uint32_t m_tick = 0;
    std::uint32_t m_next_id = 1;
    std::uint32_t m_ticks_since_state = 0;
    std::map<net_transport::PeerId, std::deque<net_replication::Input>> m_inputs;
    // Inputs each guest may still have used beyond one a step, to catch up, and those dropped
    // since the last report, which was at the host step in m_input_reports.
    std::map<net_transport::PeerId, double> m_input_credit;
    std::map<net_transport::PeerId, std::pair<std::uint32_t, std::uint32_t>> m_input_reports;
    std::vector<std::byte> m_message;
    std::unordered_map<net_transport::PeerId, std::uint32_t> m_teams;
    std::unordered_map<net_transport::PeerId, core::Vec3> m_viewpoints;
    bool m_told_no_filters = false;

    // A guest.
    net_transport::PeerId m_host = 0;
    std::uint32_t m_input_tick = 0;
    std::uint32_t m_next_spawn_key = 0;
    bool m_reconcile = false;
    bool m_playing = false;
    std::uint32_t m_playing_epoch = 0;
    double m_playback = 0.0;
    std::unordered_map<std::uint32_t, Entity> m_entities;
    // Where on_predict put the entities this guest controls, and how far from it they are shown
    // while a correction is hidden.
    std::unordered_map<Entity, core::Vec3> m_simulated;
    std::unordered_map<Entity, core::Vec3> m_offsets;
    // The input tick that made each entity this guest made first, by its spawn key.
    std::unordered_map<std::uint32_t, std::uint32_t> m_spawn_ticks;
    Stats m_stats;
};

} // namespace dream::runtime
