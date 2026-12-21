// Snapshots of the host's world (ADR 0115). The host keeps its latest states, and writes each guest
// only what changed since the newest state that guest confirmed; a guest keeps the states it got,
// to show the world between two of them, and sends each input with copies of the ones the host may
// have missed. Every message is sent unreliably: a lost state is replaced by the next one.
//
// With a filter (ADR 0135), each guest has its own view of the host's states: the entities it may
// see, and of those its budget left out, what it had before. The host keeps each guest's views to
// write the next against, so the message is the same for both.
//
// A state:  'S' 1 epoch tick baseline tick_rate(2 bytes) you last_input
//           changed-count { id flags [owner spawn_key kind] component-count { type size bytes } }
//           removed-count { id }
// An input: 'I' 1 acked-epoch acked-tick newest-tick count { size bytes }, newest first, one tick
//           apart.
// Numbers are unsigned LEB128 varints, but for tick_rate.

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/net_replication/net_replication.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace dream::modules {
namespace {

using namespace net_replication;

constexpr std::byte k_state{'S'};
constexpr std::byte k_input{'I'};
constexpr std::byte k_version{1};

// An entity's flags: its components replace the ones it had, and its owner, spawn key and kind
// follow.
constexpr std::uint8_t k_whole = 1;
constexpr std::uint8_t k_header = 2;

// A guest keeps at most this many inputs the host hasn't confirmed.
constexpr std::size_t k_most_pending = 512;

class Writer {
public:
    explicit Writer(std::vector<std::byte>& bytes) : m_bytes(bytes) {}

    void byte(std::byte value) {
        m_bytes.push_back(value);
    }
    void number(std::uint64_t value) {
        while (value >= 0x80) {
            m_bytes.push_back(static_cast<std::byte>((value & 0x7f) | 0x80));
            value >>= 7;
        }
        m_bytes.push_back(static_cast<std::byte>(value));
    }
    void u16(std::uint16_t value) {
        m_bytes.push_back(static_cast<std::byte>(value & 0xff));
        m_bytes.push_back(static_cast<std::byte>(value >> 8));
    }
    void bytes(std::span<const std::byte> data) {
        number(data.size());
        m_bytes.insert(m_bytes.end(), data.begin(), data.end());
    }

private:
    std::vector<std::byte>& m_bytes;
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : m_bytes(bytes) {}

    std::byte byte() {
        if (m_at >= m_bytes.size()) {
            m_ok = false;
            return {};
        }
        return m_bytes[m_at++];
    }
    std::uint64_t number() {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const auto part = static_cast<std::uint8_t>(byte());
            if (!m_ok) {
                return 0;
            }
            value |= static_cast<std::uint64_t>(part & 0x7f) << shift;
            if ((part & 0x80) == 0) {
                return value;
            }
        }
        m_ok = false;
        return 0;
    }
    std::uint32_t u32() {
        const std::uint64_t value = number();
        if (value > 0xffffffffu) {
            m_ok = false;
        }
        return static_cast<std::uint32_t>(value);
    }
    std::uint16_t u16() {
        const auto low = static_cast<std::uint16_t>(byte());
        const auto high = static_cast<std::uint16_t>(byte());
        return static_cast<std::uint16_t>(low | (high << 8));
    }
    std::vector<std::byte> bytes() {
        const std::uint64_t size = number();
        if (!m_ok || size > m_bytes.size() - m_at) {
            m_ok = false;
            return {};
        }
        std::vector<std::byte> data(m_bytes.begin() + static_cast<std::ptrdiff_t>(m_at),
                                    m_bytes.begin() + static_cast<std::ptrdiff_t>(m_at + size));
        m_at += size;
        return data;
    }
    // A count of things at least `smallest` bytes each, which the message must have room for.
    std::size_t count(std::size_t smallest) {
        const std::uint64_t value = number();
        if (!m_ok || value > (m_bytes.size() - m_at) / std::max<std::size_t>(smallest, 1)) {
            m_ok = false;
            return 0;
        }
        return static_cast<std::size_t>(value);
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

const EntityState* find_entity(const WorldState& state, std::uint32_t id) {
    const auto found = std::ranges::lower_bound(state.entities, id, {}, &EntityState::id);
    return found != state.entities.end() && found->id == id ? &*found : nullptr;
}

bool same_types(const EntityState& a, const EntityState& b) {
    return std::ranges::equal(a.components, b.components, {}, &ComponentState::type,
                              &ComponentState::type);
}

// Writes how `entity` changed from `before`, or whole without it.
void write_entity(Writer& writer, const EntityState& entity, const EntityState* before) {
    std::uint8_t flags = 0;
    if (before == nullptr || !same_types(*before, entity)) {
        flags |= k_whole;
    }
    if (before == nullptr || before->owner != entity.owner ||
        before->spawn_key != entity.spawn_key || before->kind != entity.kind) {
        flags |= k_header;
    }
    writer.number(entity.id);
    writer.byte(static_cast<std::byte>(flags));
    if ((flags & k_header) != 0) {
        writer.number(entity.owner);
        writer.number(entity.spawn_key);
        writer.number(entity.kind);
    }
    std::size_t components = 0;
    for (std::size_t i = 0; i < entity.components.size(); ++i) {
        if ((flags & k_whole) != 0 || entity.components[i] != before->components[i]) {
            ++components;
        }
    }
    writer.number(components);
    for (std::size_t i = 0; i < entity.components.size(); ++i) {
        if ((flags & k_whole) != 0 || entity.components[i] != before->components[i]) {
            writer.number(entity.components[i].type);
            writer.bytes(entity.components[i].data);
        }
    }
}

// Writes `state` as the changes from `baseline`, or whole without one.
void write_changes(Writer& writer, const WorldState& state, const WorldState* baseline) {
    std::vector<std::byte> changed;
    Writer entities(changed);
    std::size_t count = 0;
    for (const EntityState& entity : state.entities) {
        const EntityState* before =
            baseline != nullptr ? find_entity(*baseline, entity.id) : nullptr;
        if (before != nullptr && *before == entity) {
            continue;
        }
        ++count;
        write_entity(entities, entity, before);
    }
    writer.number(count);
    for (const std::byte value : changed) {
        writer.byte(value);
    }
    std::vector<std::uint32_t> removed;
    if (baseline != nullptr) {
        for (const EntityState& entity : baseline->entities) {
            if (find_entity(state, entity.id) == nullptr) {
                removed.push_back(entity.id);
            }
        }
    }
    writer.number(removed.size());
    for (const std::uint32_t id : removed) {
        writer.number(id);
    }
}

// Applies changes written by write_changes to `state`, which starts as their baseline.
bool read_changes(Reader& reader, WorldState& state) {
    const std::size_t count = reader.count(3);
    std::vector<EntityState> changed;
    changed.reserve(count);
    for (std::size_t i = 0; i < count && reader.ok(); ++i) {
        const std::uint32_t id = reader.u32();
        const auto flags = static_cast<std::uint8_t>(reader.byte());
        EntityState entity;
        if (const EntityState* before = find_entity(state, id); before != nullptr) {
            entity = *before;
        } else if ((flags & k_whole) == 0 || (flags & k_header) == 0) {
            // Changes to an entity the baseline doesn't have.
            return false;
        }
        entity.id = id;
        if ((flags & k_header) != 0) {
            entity.owner = reader.u32();
            entity.spawn_key = reader.u32();
            entity.kind = static_cast<std::uint16_t>(reader.u32());
        }
        if ((flags & k_whole) != 0) {
            entity.components.clear();
        }
        const std::size_t components = reader.count(2);
        for (std::size_t c = 0; c < components && reader.ok(); ++c) {
            ComponentState component;
            component.type = static_cast<std::uint16_t>(reader.u32());
            component.data = reader.bytes();
            const auto place = std::ranges::lower_bound(entity.components, component.type, {},
                                                        &ComponentState::type);
            if (place != entity.components.end() && place->type == component.type) {
                *place = std::move(component);
            } else if ((flags & k_whole) != 0) {
                entity.components.insert(place, std::move(component));
            } else {
                // A component the entity didn't have, which only a whole entity can bring.
                return false;
            }
        }
        changed.push_back(std::move(entity));
    }
    const std::size_t removed = reader.count(1);
    std::vector<std::uint32_t> removed_ids;
    for (std::size_t i = 0; i < removed && reader.ok(); ++i) {
        removed_ids.push_back(reader.u32());
    }
    if (!reader.ok() || !reader.at_end()) {
        return false;
    }
    for (EntityState& entity : changed) {
        const auto place = std::ranges::lower_bound(state.entities, entity.id, {}, &EntityState::id);
        if (place != state.entities.end() && place->id == entity.id) {
            *place = std::move(entity);
        } else {
            state.entities.insert(place, std::move(entity));
        }
    }
    std::erase_if(state.entities, [&](const EntityState& entity) {
        return std::ranges::find(removed_ids, entity.id) != removed_ids.end();
    });
    return true;
}

class SnapshotReplication final : public ReplicationBackend {
public:
    SnapshotReplication(std::size_t history, std::size_t input_copies)
        : m_history_size(history), m_input_copies(input_copies) {}

    bool available() const override {
        return true;
    }

    void host_add_state(const WorldState& state, std::uint16_t tick_rate) override {
        m_tick_rate = tick_rate;
        WorldState kept = state;
        kept.epoch = m_epoch;
        m_history.push_back(std::move(kept));
        while (m_history.size() > m_history_size) {
            m_history.pop_front();
        }
    }

    void host_write_state(std::uint32_t peer, std::vector<std::byte>& message) override {
        message.clear();
        if (m_history.empty()) {
            return;
        }
        const WorldState& state = m_history.back();
        HostPeer& known = m_peers[peer];
        const WorldState* baseline = nullptr;
        if (!known.views.empty()) {
            // The guest has filtered views, which the host's whole states aren't: it starts again
            // from a whole one.
            known.views.clear();
            known.waited.clear();
        } else if (known.acked_epoch == m_epoch && known.acked != 0) {
            const auto found = std::ranges::find(m_history, known.acked, &WorldState::tick);
            if (found != m_history.end()) {
                baseline = &*found;
            }
        }
        write(peer, known, state, baseline, message);
    }

    bool host_filters() const override {
        return true;
    }

    void host_write_filtered_state(std::uint32_t peer, const PeerFilter& filter,
                                   std::vector<std::byte>& message) override {
        message.clear();
        if (m_history.empty()) {
            return;
        }
        const WorldState& newest = m_history.back();
        HostPeer& known = m_peers[peer];
        const WorldState* baseline = nullptr;
        if (known.acked_epoch == m_epoch && known.acked != 0) {
            const auto found = std::ranges::find(known.views, known.acked, &WorldState::tick);
            if (found != known.views.end()) {
                baseline = &*found;
            }
        }

        // What the guest may see, with what it has of each, most waited for first.
        struct Candidate {
            const EntityState* now = nullptr;
            const EntityState* before = nullptr;
            float priority = 0.0f;
            float order = 0.0f;
        };
        std::vector<Candidate> candidates;
        candidates.reserve(filter.entities.size());
        std::unordered_map<std::uint32_t, float> waited;
        for (const Relevant& relevant : filter.entities) {
            const EntityState* now = find_entity(newest, relevant.id);
            if (now == nullptr) {
                continue;
            }
            const auto before_wait = known.waited.find(relevant.id);
            const float wait = before_wait != known.waited.end() ? before_wait->second : 0.0f;
            const float priority = std::isnan(relevant.priority) ? 0.0f : relevant.priority;
            candidates.push_back(
                {.now = now,
                 .before = baseline != nullptr ? find_entity(*baseline, relevant.id) : nullptr,
                 .priority = priority,
                 .order = wait + priority});
            waited.insert_or_assign(relevant.id, wait);
        }
        if (filter.byte_budget > 0) {
            std::ranges::stable_sort(candidates, std::ranges::greater{}, &Candidate::order);
        }

        WorldState view;
        view.tick = newest.tick;
        view.epoch = m_epoch;
        view.entities.reserve(candidates.size());
        std::size_t spent = 0;
        std::vector<std::byte> scratch;
        for (const Candidate& candidate : candidates) {
            const std::uint32_t id = candidate.now->id;
            const bool send = candidate.before == nullptr || !(*candidate.before == *candidate.now);
            if (send && filter.byte_budget > 0) {
                scratch.clear();
                Writer sizer(scratch);
                write_entity(sizer, *candidate.now, candidate.before);
                if (std::isinf(candidate.priority) ||
                    spent + scratch.size() <= filter.byte_budget) {
                    spent += scratch.size();
                } else {
                    ++m_stats.changes_deferred;
                    waited[id] += candidate.priority;
                    if (candidate.before != nullptr) {
                        view.entities.push_back(*candidate.before);
                    }
                    continue;
                }
            }
            waited[id] = 0.0f;
            view.entities.push_back(*candidate.now);
        }
        std::ranges::sort(view.entities, {}, &EntityState::id);
        known.waited = std::move(waited);

        write(peer, known, view, baseline, message);
        if (!known.views.empty() && known.views.back().tick == view.tick) {
            known.views.back() = std::move(view);
        } else {
            known.views.push_back(std::move(view));
        }
        while (known.views.size() > m_history_size) {
            known.views.pop_front();
        }
    }

    void host_read(std::uint32_t peer, std::span<const std::byte> message,
                   std::vector<Input>& inputs) override {
        Reader reader(message);
        if (reader.byte() != k_input || reader.byte() != k_version) {
            return;
        }
        const std::uint32_t acked_epoch = reader.u32();
        const std::uint32_t acked = reader.u32();
        const std::uint32_t newest = reader.u32();
        const std::size_t count = reader.count(1);
        std::vector<Input> received;
        for (std::size_t i = 0; i < count && reader.ok(); ++i) {
            Input input;
            input.tick = newest - static_cast<std::uint32_t>(i);
            input.data = reader.bytes();
            received.push_back(std::move(input));
        }
        if (!reader.ok() || !reader.at_end() || count > newest) {
            return;
        }
        HostPeer& known = m_peers[peer];
        if (acked_epoch == m_epoch && (known.acked_epoch != m_epoch || acked > known.acked)) {
            known.acked_epoch = m_epoch;
            known.acked = acked;
        }
        if (newest <= known.last_input) {
            return;
        }
        const std::uint32_t oldest_new =
            std::max(known.last_input + 1, newest - static_cast<std::uint32_t>(count) + 1);
        m_stats.inputs_lost += oldest_new - (known.last_input + 1);
        for (auto it = received.rbegin(); it != received.rend(); ++it) {
            if (it->tick >= oldest_new) {
                inputs.push_back(std::move(*it));
                ++m_stats.inputs_received;
            }
        }
        known.last_input = newest;
    }

    void host_applied(std::uint32_t peer, std::uint32_t input_tick) override {
        HostPeer& known = m_peers[peer];
        known.applied = std::max(known.applied, std::min(input_tick, known.last_input));
    }

    void host_remove_peer(std::uint32_t peer) override {
        m_peers.erase(peer);
    }

    void host_restart() override {
        ++m_epoch;
        m_history.clear();
        for (auto& [peer, known] : m_peers) {
            known.views.clear();
            known.waited.clear();
        }
    }

    bool guest_read(std::span<const std::byte> message) override {
        Reader reader(message);
        if (reader.byte() != k_state || reader.byte() != k_version) {
            return false;
        }
        const std::uint32_t epoch = reader.u32();
        const std::uint32_t tick = reader.u32();
        const std::uint32_t baseline = reader.u32();
        const std::uint16_t tick_rate = reader.u16();
        const std::uint32_t you = reader.u32();
        const std::uint32_t last_input = reader.u32();
        if (!reader.ok() || tick == 0 || tick_rate == 0 ||
            (m_view.has_value() && epoch < m_view->state.epoch) || m_states.contains(tick)) {
            return false;
        }
        const bool new_epoch = m_view.has_value() && epoch > m_view->state.epoch;
        WorldState state;
        if (baseline != 0) {
            const auto found = m_states.find(baseline);
            if (new_epoch || found == m_states.end()) {
                ++m_stats.states_dropped;
                return false;
            }
            state = found->second;
        }
        state.tick = tick;
        state.epoch = epoch;
        if (!read_changes(reader, state)) {
            ++m_stats.states_dropped;
            return false;
        }
        ++m_stats.states_received;
        if (new_epoch) {
            m_states.clear();
        }
        m_states.insert_or_assign(tick, state);
        while (m_states.size() > m_history_size) {
            m_states.erase(m_states.begin());
        }
        if (m_view.has_value() && !new_epoch && tick <= m_view->state.tick) {
            return false;
        }
        m_view = GuestView{.state = std::move(state),
                           .you = you,
                           .last_input = last_input,
                           .tick_rate = tick_rate};
        while (!m_pending.empty() && m_pending.front().tick <= last_input) {
            m_pending.pop_front();
        }
        m_pending_view.assign(m_pending.begin(), m_pending.end());
        return true;
    }

    const GuestView* guest_view() const override {
        return m_view.has_value() ? &*m_view : nullptr;
    }

    bool guest_sample(double tick, Sample& sample) const override {
        if (m_states.empty()) {
            return false;
        }
        const auto after =
            m_states.lower_bound(static_cast<std::uint32_t>(std::clamp(std::ceil(tick), 0.0, 4.0e9)));
        if (after == m_states.end()) {
            sample = Sample{&m_states.rbegin()->second, &m_states.rbegin()->second, 1.0f};
        } else if (after == m_states.begin() || static_cast<double>(after->first) == tick) {
            sample = Sample{&after->second, &after->second, 1.0f};
        } else {
            const auto before = std::prev(after);
            const double span = static_cast<double>(after->first - before->first);
            const double alpha = (tick - static_cast<double>(before->first)) / span;
            sample = Sample{&before->second, &after->second,
                            static_cast<float>(std::clamp(alpha, 0.0, 1.0))};
        }
        return true;
    }

    void guest_write_input(const Input& input, std::vector<std::byte>& message) override {
        message.clear();
        if (!m_pending.empty() && input.tick != m_pending.back().tick + 1) {
            // The ticks of the inputs in one message must follow one another.
            m_pending.clear();
        }
        m_pending.push_back(input);
        while (m_pending.size() > k_most_pending) {
            m_pending.pop_front();
        }
        m_pending_view.assign(m_pending.begin(), m_pending.end());
        Writer writer(message);
        writer.byte(k_input);
        writer.byte(k_version);
        writer.number(m_view.has_value() ? m_view->state.epoch : 0);
        writer.number(m_states.empty() ? 0 : m_states.rbegin()->first);
        writer.number(input.tick);
        const std::size_t copies = std::min(m_pending.size(), m_input_copies);
        writer.number(copies);
        for (std::size_t i = 0; i < copies; ++i) {
            writer.bytes(m_pending[m_pending.size() - 1 - i].data);
        }
    }

    std::span<const Input> guest_pending_inputs() const override {
        return m_pending_view;
    }

    void guest_restart() override {
        m_states.clear();
        m_view.reset();
        m_pending.clear();
        m_pending_view.clear();
    }

    Stats stats() const override {
        return m_stats;
    }

private:
    struct HostPeer {
        std::uint32_t acked_epoch = 0;
        std::uint32_t acked = 0;
        // The newest input read, and the newest the game has used.
        std::uint32_t last_input = 0;
        std::uint32_t applied = 0;
        // With a filter: the views the guest was sent, oldest first, and how much priority each
        // entity's changes have gathered while they waited.
        std::deque<WorldState> views;
        std::unordered_map<std::uint32_t, float> waited;
    };

    void write(std::uint32_t peer, const HostPeer& known, const WorldState& state,
               const WorldState* baseline, std::vector<std::byte>& message) {
        Writer writer(message);
        writer.byte(k_state);
        writer.byte(k_version);
        writer.number(m_epoch);
        writer.number(state.tick);
        writer.number(baseline != nullptr ? baseline->tick : 0);
        writer.u16(m_tick_rate);
        writer.number(peer);
        writer.number(known.applied);
        write_changes(writer, state, baseline);
        ++m_stats.states_sent;
        m_stats.state_bytes_sent += message.size();
    }

    std::size_t m_history_size;
    std::size_t m_input_copies;
    Stats m_stats;

    std::deque<WorldState> m_history;
    std::unordered_map<std::uint32_t, HostPeer> m_peers;
    std::uint32_t m_epoch = 1;
    std::uint16_t m_tick_rate = 60;

    std::map<std::uint32_t, WorldState> m_states;
    std::optional<GuestView> m_view;
    std::deque<Input> m_pending;
    std::vector<Input> m_pending_view;
};

core::Result<std::unique_ptr<ReplicationBackend>> create(const core::Config& config) {
    const std::int64_t history = config.get_int("replication.history").value_or(64);
    const std::int64_t copies = config.get_int("replication.input_copies").value_or(16);
    if (history < 2 || history > 1024) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'replication.history' must be from 2 to 1024"};
    }
    if (copies < 1 || copies > 64) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'replication.input_copies' must be from 1 to 64"};
    }
    return std::unique_ptr<ReplicationBackend>{std::make_unique<SnapshotReplication>(
        static_cast<std::size_t>(history), static_cast<std::size_t>(copies))};
}

} // namespace

[[nodiscard]] core::Result<void> register_net_replication_snapshot(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<ReplicationBackend>{.name = "snapshot", .create = &create});
}

} // namespace dream::modules
