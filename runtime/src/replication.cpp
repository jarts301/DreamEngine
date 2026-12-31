#include "dream/runtime/replication.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/network.h"
#include "dream/runtime/physics_3d.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <tuple>
#include <utility>

namespace dream::runtime {

using net_replication::EntityState;
using net_replication::GuestView;
using net_replication::ReplicationBackend;
using net_replication::Sample;
using net_replication::WorldState;
using net_transport::Delivery;
using net_transport::Event;

namespace {

// Rotations go as four 16-bit numbers, which keeps them to a ten-thousandth.
std::int16_t pack_unit(float value) {
    return static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
}

float unpack_unit(std::int16_t value) {
    return static_cast<float>(value) / 32767.0f;
}

void write_transform(const Transform& transform, NetWriter& writer) {
    writer.put(transform.position);
    const core::Quat rotation = core::normalized(transform.rotation);
    writer.put(pack_unit(rotation.x))
        .put(pack_unit(rotation.y))
        .put(pack_unit(rotation.z))
        .put(pack_unit(rotation.w));
    const bool unit_scale = transform.scale == core::Vec3{1.0f, 1.0f, 1.0f};
    writer.put(static_cast<std::uint8_t>(unit_scale ? 0 : 1));
    if (!unit_scale) {
        writer.put(transform.scale);
    }
}

bool read_transform(NetReader& reader, Transform& transform) {
    const core::Vec3 position = reader.vec3();
    core::Quat rotation;
    rotation.x = unpack_unit(reader.get<std::int16_t>());
    rotation.y = unpack_unit(reader.get<std::int16_t>());
    rotation.z = unpack_unit(reader.get<std::int16_t>());
    rotation.w = unpack_unit(reader.get<std::int16_t>());
    core::Vec3 scale{1.0f, 1.0f, 1.0f};
    if (reader.get<std::uint8_t>() != 0) {
        scale = reader.vec3();
    }
    if (!reader.ok()) {
        return false;
    }
    transform.position = position;
    transform.rotation = core::normalized(rotation);
    transform.scale = scale;
    return true;
}

Transform blend_transform(const Transform& from, const Transform& to, float alpha) {
    Transform blended = to;
    blended.position = core::lerp(from.position, to.position, alpha);
    blended.rotation = core::slerp(from.rotation, to.rotation, alpha);
    blended.scale = core::lerp(from.scale, to.scale, alpha);
    return blended;
}

const EntityState* find_state(const WorldState& state, std::uint32_t id) {
    const auto found = std::ranges::lower_bound(state.entities, id, {}, &EntityState::id);
    return found != state.entities.end() && found->id == id ? &*found : nullptr;
}

float length(core::Vec3 value) {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

} // namespace

Replication::Replication() {
    add_component<Transform>(k_transform, ComponentCodec<Transform>{.write = &write_transform,
                                                                    .read = &read_transform,
                                                                    .blend = &blend_transform});
}

Replication::~Replication() = default;

core::Result<ReplicationSettings> Replication::read_settings(const core::Config& config) {
    ReplicationSettings settings;
    for (const auto& [key, field, least, most, scale] :
         {std::tuple{std::string_view("replication.send_rate"), &settings.send_rate, 1.0, 240.0,
                     1.0},
          std::tuple{std::string_view("replication.delay_ms"), &settings.delay_seconds, 0.0, 2000.0,
                     0.001},
          std::tuple{std::string_view("replication.smoothing_ms"), &settings.smoothing_seconds, 0.0,
                     2000.0, 0.001},
          std::tuple{std::string_view("replication.snap_distance"), &settings.snap_distance, 0.0,
                     1.0e6, 1.0},
          std::tuple{std::string_view("replication.near_distance"), &settings.near_distance, 0.1,
                     1.0e6, 1.0},
          std::tuple{std::string_view("replication.bytes_per_second"), &settings.bytes_per_second,
                     0.0, 1.0e9, 1.0}}) {
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<double> value = config.get_float(key);
        if (!value.has_value() || *value < least || *value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from {} to {}", key, least, most)};
        }
        *field = *value * scale;
    }
    if (config.contains("replication.relevance")) {
        const std::optional<std::string_view> rule = config.get_string("replication.relevance");
        if (rule == std::optional<std::string_view>("everyone")) {
            settings.relevance = Relevance::Rule::Everyone;
        } else if (rule == std::optional<std::string_view>("near")) {
            settings.relevance = Relevance::Rule::Near;
        } else {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'replication.relevance' is \"everyone\" or \"near\""};
        }
    }
    return settings;
}

core::Result<void> Replication::initialize(App& app, Network& network) {
    if (!app.has_module<ReplicationBackend>()) {
        DREAM_LOG_INFO("The project lists no net_replication module, so it has no replication");
        m_network = &network;
        return {};
    }
    core::Result<std::unique_ptr<ReplicationBackend>> created =
        app.create_module<ReplicationBackend>();
    if (!created.has_value()) {
        return created.error();
    }
    return initialize(app.config(), std::move(created).value(), network);
}

core::Result<void> Replication::initialize(const core::Config& config,
                                           std::unique_ptr<ReplicationBackend> backend,
                                           Network& network) {
    core::Result<ReplicationSettings> settings = read_settings(config);
    if (!settings.has_value()) {
        return settings.error();
    }
    m_settings = settings.value();
    m_backend = std::move(backend);
    m_network = &network;
    return {};
}

bool Replication::available() const {
    return m_backend != nullptr && m_backend->available() && m_network != nullptr &&
           m_network->available();
}

void Replication::add_codec(std::uint16_t type, Codec codec) {
    m_codecs.insert_or_assign(type, std::move(codec));
}

void Replication::number_by_name(World& world) {
    Registry& registry = world.registry();
    std::vector<std::pair<std::string, Entity>> named;
    for (const auto [entity, replicated, name] : registry.view<Replicated, Name>().each()) {
        if (replicated.id == 0) {
            named.emplace_back(name.value, entity);
        }
    }
    std::ranges::sort(named);
    std::uint32_t id = 1;
    for (const auto& [name, entity] : named) {
        registry.get<Replicated>(entity).id = id++;
    }
}

void Replication::start_host(std::uint16_t tick_rate) {
    stop();
    m_role = Role::Host;
    m_tick_rate = std::max<std::uint16_t>(tick_rate, 1);
}

void Replication::start_guest(net_transport::PeerId host) {
    stop();
    m_role = Role::Guest;
    m_host = host;
}

void Replication::stop() {
    if (m_backend != nullptr) {
        m_backend->host_restart();
        m_backend->guest_restart();
    }
    m_role = Role::None;
    m_inputs.clear();
    // The next start's guests can have the same peers' numbers.
    m_input_credit.clear();
    m_input_reports.clear();
    m_teams.clear();
    m_viewpoints.clear();
    m_host = 0;
    m_reconcile = false;
    m_playing = false;
    m_entities.clear();
    m_simulated.clear();
    m_offsets.clear();
    m_spawn_ticks.clear();
}

void Replication::read_messages() {
    for (const Event& event : m_network->events()) {
        if (event.kind == Event::Kind::Disconnected && m_role == Role::Host) {
            m_backend->host_remove_peer(event.peer);
            m_inputs.erase(event.peer);
            m_input_credit.erase(event.peer);
            m_input_reports.erase(event.peer);
            m_teams.erase(event.peer);
            m_viewpoints.erase(event.peer);
        }
        if (event.kind != Event::Kind::Received || event.channel != k_channel) {
            continue;
        }
        if (m_role == Role::Host) {
            std::vector<net_replication::Input> inputs;
            m_backend->host_read(event.peer, event.data, inputs);
            std::deque<net_replication::Input>& queued = m_inputs[event.peer];
            for (net_replication::Input& input : inputs) {
                queued.push_back(std::move(input));
            }
        } else if (m_role == Role::Guest && event.peer == m_host) {
            if (m_backend->guest_read(event.data)) {
                m_reconcile = true;
            }
        }
    }
}

void Replication::update(World& world, double frame_seconds) {
    if (!available() || m_role == Role::None) {
        return;
    }
    read_messages();
    if (m_role == Role::Guest) {
        guest_update(world, frame_seconds);
    } else if (m_role == Role::Host && m_network->stalled_seconds() > 0.0) {
        // This host was stopped, as in the background, while its guests played on: the inputs
        // that waited for it are too old to use, and no guest's fault, so none is reported.
        for (auto& [peer, queued] : m_inputs) {
            while (queued.size() > most_queued_inputs()) {
                m_backend->host_applied(peer, queued.front().tick);
                queued.pop_front();
                ++m_stats.inputs_dropped;
            }
        }
    }
}

std::size_t Replication::most_queued_inputs() const {
    const std::size_t most_waiting = std::max<std::size_t>(2, m_tick_rate / 12);
    return std::max<std::size_t>(most_waiting * 2, m_tick_rate);
}

void Replication::host_apply_inputs(World& world) {
    if (m_role != Role::Host) {
        return;
    }
    // A guest made one input a step, and predicted with each: the host uses them one a step too,
    // so what the guest applies again after a state matches what the host has yet to do. Those
    // that arrive together wait a step or two, which evens out the network's jitter; more than
    // a twelfth of a second's waiting catches up.
    const std::size_t most_waiting = std::max<std::size_t>(2, m_tick_rate / 12);
    // A guest can't make inputs faster than its steps, whatever it sends (ADR 0121). Catching up
    // after a stall spends what was saved while none came, up to a second's, and a guest whose
    // clock runs up to 2% fast still keeps up; over time no guest gets more than one input a
    // step. More than a second's worth waiting is more than any honest guest sends: the oldest
    // are dropped.
    const double most_credit = std::max(4.0, static_cast<double>(m_tick_rate));
    const std::size_t most_queued = most_queued_inputs();
    for (auto& [peer, queued] : m_inputs) {
        const auto credit = m_input_credit.try_emplace(peer, most_credit).first;
        credit->second = std::min(most_credit, credit->second + 1.02);
        std::uint32_t dropped = 0;
        while (queued.size() > most_queued) {
            m_backend->host_applied(peer, queued.front().tick);
            queued.pop_front();
            ++dropped;
        }
        if (dropped > 0) {
            m_stats.inputs_dropped += dropped;
            auto& [unreported, reported_at] = m_input_reports[peer];
            unreported += dropped;
            if (reported_at == 0 || m_tick - reported_at >= m_tick_rate) {
                reported_at = std::max<std::uint32_t>(m_tick, 1);
                const std::string detail =
                    std::format("{} inputs faster than the game's steps", unreported);
                DREAM_LOG_WARNING("Peer {}: {}", peer, detail);
                if (on_report) {
                    on_report(anti_cheat::Report{.player = peer,
                                                 .kind = anti_cheat::Kind::TooManyInputs,
                                                 .count = unreported,
                                                 .detail = detail});
                }
                unreported = 0;
            }
        }
        std::size_t take = queued.empty() ? 0 : 1;
        if (queued.size() > most_waiting) {
            take += queued.size() - most_waiting;
        }
        take = std::min(take, static_cast<std::size_t>(std::max(0.0, credit->second)));
        credit->second -= static_cast<double>(take);
        for (std::size_t i = 0; i < take; ++i) {
            const net_replication::Input input = std::move(queued.front());
            queued.pop_front();
            if (on_input) {
                on_input(world, peer, input.data);
            }
            m_backend->host_applied(peer, input.tick);
        }
    }
}

void Replication::host_send_state(World& world) {
    if (m_role != Role::Host || !available()) {
        return;
    }
    ++m_tick;
    const auto ticks_per_state = static_cast<std::uint32_t>(
        std::max(1.0, std::round(static_cast<double>(m_tick_rate) / m_settings.send_rate)));
    if (++m_ticks_since_state < ticks_per_state) {
        return;
    }
    m_ticks_since_state = 0;

    Registry& registry = world.registry();
    WorldState state;
    state.tick = m_tick;
    for (const auto [entity, replicated] : registry.view<Replicated>().each()) {
        m_next_id = std::max(m_next_id, replicated.id + 1);
    }
    for (const auto [entity, replicated] : registry.view<Replicated>().each()) {
        if (replicated.id == 0) {
            replicated.id = m_next_id++;
        }
        EntityState entity_state{.id = replicated.id,
                                 .owner = replicated.owner,
                                 .spawn_key = replicated.spawn_key,
                                 .kind = replicated.kind};
        for (const auto& [type, codec] : m_codecs) {
            std::vector<std::byte> bytes;
            if (codec.write(registry, entity, bytes)) {
                entity_state.components.push_back({type, std::move(bytes)});
            }
        }
        state.entities.push_back(std::move(entity_state));
    }
    std::ranges::sort(state.entities, {}, &EntityState::id);
    m_backend->host_add_state(state, m_tick_rate);
    if (uses_relevance(world)) {
        send_filtered(world, state, ticks_per_state);
        return;
    }
    for (const net_transport::PeerId peer : m_network->peers()) {
        m_backend->host_write_state(peer, m_message);
        if (!m_message.empty()) {
            (void)m_network->send(peer, k_channel, Delivery::Unreliable, m_message);
        }
    }
}

bool Replication::uses_relevance(const World& world) const {
    const auto relevances = world.registry().view<const Relevance>();
    return m_settings.relevance != Relevance::Rule::Everyone || m_settings.bytes_per_second > 0.0 ||
           relevances.begin() != relevances.end();
}

void Replication::send_filtered(const World& world, const WorldState& state,
                                std::uint32_t ticks_per_state) {
    if (!m_backend->host_filters()) {
        // Sending everything would show guests what they may not see.
        if (!m_told_no_filters) {
            m_told_no_filters = true;
            DREAM_LOG_ERROR("The net_replication module can't send each guest only what it may "
                            "see, so the game's relevance stops replication (ADR 0135)");
        }
        return;
    }
    const Registry& registry = world.registry();
    const std::span<const net_transport::PeerId> peers = m_network->peers();
    const auto cell = static_cast<float>(m_settings.near_distance);

    // Where each guest sees from, and the same by grid cells of near_distance.
    std::unordered_map<net_transport::PeerId, std::vector<core::Vec3>> eyes;
    for (const auto& [peer, where] : m_viewpoints) {
        eyes[peer].push_back(where);
    }
    for (const auto [entity, replicated, transform] :
         registry.view<const Replicated, const Transform>().each()) {
        if (replicated.owner != 0) {
            eyes[replicated.owner].push_back(transform.position);
        }
    }
    const auto cell_of = [cell](float value) {
        return static_cast<std::int64_t>(std::floor(value / cell));
    };
    const auto cell_key = [](std::int64_t x, std::int64_t y, std::int64_t z) {
        constexpr std::uint64_t mask = (1u << 21) - 1;
        return ((static_cast<std::uint64_t>(x) & mask) << 42) |
               ((static_cast<std::uint64_t>(y) & mask) << 21) |
               (static_cast<std::uint64_t>(z) & mask);
    };
    std::unordered_map<std::uint64_t, std::vector<std::pair<net_transport::PeerId, core::Vec3>>>
        grid;
    std::vector<std::pair<net_transport::PeerId, core::Vec3>> every_eye;
    for (const auto& [peer, places] : eyes) {
        for (const core::Vec3 where : places) {
            grid[cell_key(cell_of(where.x), cell_of(where.y), cell_of(where.z))].emplace_back(
                peer, where);
            every_eye.emplace_back(peer, where);
        }
    }

    std::unordered_map<std::uint32_t, Entity> by_id;
    for (const auto [entity, replicated] : registry.view<const Replicated>().each()) {
        by_id.insert_or_assign(replicated.id, entity);
    }
    const bool budgeted = m_settings.bytes_per_second > 0.0;
    std::unordered_map<net_transport::PeerId, std::vector<net_replication::Relevant>> lists;
    for (const net_transport::PeerId peer : peers) {
        lists[peer].reserve(state.entities.size());
    }
    std::vector<net_transport::PeerId> near;
    for (const EntityState& entity_state : state.entities) {
        const Entity entity = by_id.at(entity_state.id);
        const Relevance* given = registry.try_get<Relevance>(entity);
        const Relevance relevance =
            given != nullptr ? *given : Relevance{.rule = m_settings.relevance};
        const Transform* transform = registry.try_get<Transform>(entity);
        const float reach = relevance.distance > 0.0f ? relevance.distance : cell;

        near.clear();
        if (relevance.rule == Relevance::Rule::Near && transform != nullptr) {
            const core::Vec3 at = transform->position;
            const auto add_if_near = [&](net_transport::PeerId peer, core::Vec3 where) {
                if (length(where - at) <= reach && std::ranges::find(near, peer) == near.end()) {
                    near.push_back(peer);
                }
            };
            const auto cells = static_cast<std::int64_t>(std::ceil(reach / cell));
            if (cells > 3) {
                for (const auto& [peer, where] : every_eye) {
                    add_if_near(peer, where);
                }
            } else {
                const std::int64_t x = cell_of(at.x);
                const std::int64_t y = cell_of(at.y);
                const std::int64_t z = cell_of(at.z);
                for (std::int64_t dx = -cells; dx <= cells; ++dx) {
                    for (std::int64_t dy = -cells; dy <= cells; ++dy) {
                        for (std::int64_t dz = -cells; dz <= cells; ++dz) {
                            const auto found = grid.find(cell_key(x + dx, y + dy, z + dz));
                            if (found == grid.end()) {
                                continue;
                            }
                            for (const auto& [peer, where] : found->second) {
                                add_if_near(peer, where);
                            }
                        }
                    }
                }
            }
        }

        for (const net_transport::PeerId peer : peers) {
            if (entity_state.owner == peer) {
                // A guest predicts its own, so always has them.
                lists[peer].push_back({entity_state.id, std::numeric_limits<float>::infinity()});
                continue;
            }
            bool sees = false;
            switch (relevance.rule) {
            case Relevance::Rule::Everyone:
                sees = true;
                break;
            case Relevance::Rule::Near:
                sees = std::ranges::find(near, peer) != near.end();
                break;
            case Relevance::Rule::Owner:
                break;
            case Relevance::Rule::Team: {
                const auto team = m_teams.find(peer);
                sees =
                    relevance.team != 0 && team != m_teams.end() && team->second == relevance.team;
                break;
            }
            case Relevance::Rule::Game:
                sees = is_relevant && is_relevant(world, entity, peer);
                break;
            }
            if (!sees) {
                ++m_stats.hidden;
                continue;
            }
            float priority = std::max(relevance.priority, 0.0f);
            if (budgeted && transform != nullptr) {
                if (const auto found = eyes.find(peer); found != eyes.end()) {
                    float nearest = std::numeric_limits<float>::max();
                    for (const core::Vec3 where : found->second) {
                        nearest = std::min(nearest, length(where - transform->position));
                    }
                    priority /= 1.0f + nearest / cell;
                }
            }
            lists[peer].push_back({entity_state.id, priority});
        }
    }

    const double states_per_second =
        static_cast<double>(m_tick_rate) /
        static_cast<double>(std::max<std::uint32_t>(ticks_per_state, 1));
    const std::size_t budget =
        budgeted ? std::max<std::size_t>(
                       1, static_cast<std::size_t>(m_settings.bytes_per_second / states_per_second))
                 : 0;
    for (const net_transport::PeerId peer : peers) {
        m_backend->host_write_filtered_state(
            peer, net_replication::PeerFilter{.entities = lists[peer], .byte_budget = budget},
            m_message);
        if (!m_message.empty()) {
            (void)m_network->send(peer, k_channel, Delivery::Unreliable, m_message);
        }
    }
}

void Replication::set_team(net_transport::PeerId peer, std::uint32_t team) {
    if (team == 0) {
        m_teams.erase(peer);
    } else {
        m_teams.insert_or_assign(peer, team);
    }
}

void Replication::set_viewpoint(net_transport::PeerId peer, std::optional<core::Vec3> where) {
    if (where.has_value()) {
        m_viewpoints.insert_or_assign(peer, *where);
    } else {
        m_viewpoints.erase(peer);
    }
}

bool Replication::in_sight(const Physics3D& physics, core::Vec3 from, core::Vec3 to,
                           Entity target) {
    const core::Vec3 along = to - from;
    const float distance = length(along);
    if (distance < 1.0e-4f) {
        return true;
    }
    const std::optional<RayHit3D> hit = physics.cast_ray(from, along, distance);
    return !hit.has_value() || (target != k_no_entity && hit->entity == target) ||
           hit->distance >= distance - 1.0e-3f;
}

void Replication::host_restart() {
    if (m_backend != nullptr) {
        m_backend->host_restart();
    }
}

bool Replication::controls(const World& world, Entity entity) const {
    const Replicated* replicated = world.registry().try_get<Replicated>(entity);
    if (replicated == nullptr || m_role != Role::Guest) {
        return false;
    }
    if (replicated->id == 0) {
        return replicated->spawn_key != 0;
    }
    return you() != 0 && replicated->owner == you();
}

std::uint32_t Replication::you() const {
    const GuestView* view = m_backend != nullptr ? m_backend->guest_view() : nullptr;
    return view != nullptr ? view->you : 0;
}

Entity Replication::find(std::uint32_t id) const {
    const auto found = m_entities.find(id);
    return found != m_entities.end() ? found->second : Entity{entt::null};
}

void Replication::predict_spawn(World& world, Entity entity, std::uint32_t key,
                                std::uint16_t kind) {
    world.registry().emplace_or_replace<Replicated>(
        entity, Replicated{.id = 0, .owner = you(), .spawn_key = key, .kind = kind});
    m_spawn_ticks.insert_or_assign(key, m_input_tick);
    m_simulated.insert_or_assign(entity, world.registry().get<Transform>(entity).position);
}

void Replication::show(World& world, Entity entity) {
    Transform& transform = world.registry().get<Transform>(entity);
    const auto simulated = m_simulated.find(entity);
    if (simulated == m_simulated.end()) {
        return;
    }
    const auto offset = m_offsets.find(entity);
    transform.position =
        simulated->second + (offset != m_offsets.end() ? offset->second : core::Vec3{});
}

void Replication::guest_step(World& world, std::span<const std::byte> input) {
    if (m_role != Role::Guest || !available()) {
        return;
    }
    ++m_input_tick;
    Registry& registry = world.registry();
    for (const auto [entity, replicated, transform] : registry.view<Replicated, Transform>().each()) {
        if (controls(world, entity)) {
            if (const auto simulated = m_simulated.find(entity); simulated != m_simulated.end()) {
                transform.position = simulated->second;
            }
        }
    }
    if (on_predict) {
        on_predict(world, input, false);
    }
    for (const auto [entity, replicated, transform] : registry.view<Replicated, Transform>().each()) {
        if (controls(world, entity)) {
            m_simulated.insert_or_assign(entity, transform.position);
            show(world, entity);
        }
    }
    std::vector<std::byte> message;
    m_backend->guest_write_input(
        net_replication::Input{m_input_tick, std::vector<std::byte>(input.begin(), input.end())},
        message);
    (void)m_network->send(m_host, k_channel, Delivery::Unreliable, message);
}

void Replication::apply(World& world, Entity entity, const EntityState& state) {
    Registry& registry = world.registry();
    Replicated& replicated = registry.get_or_emplace<Replicated>(entity);
    replicated.id = state.id;
    replicated.owner = state.owner;
    replicated.spawn_key = state.spawn_key;
    replicated.kind = state.kind;
    for (const net_replication::ComponentState& component : state.components) {
        if (const auto codec = m_codecs.find(component.type); codec != m_codecs.end()) {
            codec->second.read(registry, entity, component.data);
        }
    }
}

void Replication::blend(World& world, Entity entity, const EntityState* from, const EntityState& to,
                        float alpha) {
    if (from == nullptr || alpha >= 1.0f) {
        apply(world, entity, to);
        return;
    }
    apply(world, entity, alpha <= 0.0f ? *from : to);
    if (alpha <= 0.0f) {
        return;
    }
    Registry& registry = world.registry();
    for (const net_replication::ComponentState& component : to.components) {
        const auto codec = m_codecs.find(component.type);
        if (codec == m_codecs.end()) {
            continue;
        }
        const auto before = std::ranges::find(from->components, component.type,
                                              &net_replication::ComponentState::type);
        if (before == from->components.end()) {
            continue;
        }
        if (codec->second.blend) {
            codec->second.blend(registry, entity, before->data, component.data, alpha);
        } else {
            // A value that can't be blended is the older one until the newer is reached.
            codec->second.read(registry, entity, before->data);
        }
    }
}

Entity Replication::make(World& world, const EntityState& state) {
    const Entity entity = world.create_entity();
    apply(world, entity, state);
    m_entities.insert_or_assign(state.id, entity);
    if (on_spawn) {
        on_spawn(world, entity, state.kind);
    }
    return entity;
}

void Replication::forget(Entity entity) {
    m_simulated.erase(entity);
    m_offsets.erase(entity);
}

void Replication::guest_update(World& world, double frame_seconds) {
    const GuestView* view = m_backend->guest_view();
    if (view == nullptr) {
        return;
    }
    Registry& registry = world.registry();
    const std::uint32_t you = view->you;

    // The moment shown, in the host's ticks: a little behind the newest state, moving at the
    // host's pace, and eased toward that target so states arriving early or late don't jerk it.
    const double rate = view->tick_rate;
    const double target = static_cast<double>(view->state.tick) - m_settings.delay_seconds * rate;
    if (!m_playing || m_playing_epoch != view->state.epoch ||
        std::abs(target - m_playback) > rate * 0.5) {
        m_playback = target;
        m_playing = true;
        m_playing_epoch = view->state.epoch;
    } else {
        m_playback += frame_seconds * rate;
        m_playback += (target - m_playback) * std::min(1.0, frame_seconds * 2.0);
    }
    Sample sample;
    if (!m_backend->guest_sample(m_playback, sample)) {
        return;
    }

    // The entities here, by the host's numbers, and those made before the host's.
    m_entities.clear();
    std::unordered_map<std::uint32_t, Entity> predicted;
    for (const auto [entity, replicated] : registry.view<Replicated>().each()) {
        if (replicated.id != 0) {
            m_entities.insert_or_assign(replicated.id, entity);
        } else if (replicated.spawn_key != 0) {
            predicted.insert_or_assign(replicated.spawn_key, entity);
        }
    }

    // This guest's own come from the newest state; the others', from the moment shown.
    for (const EntityState& state : view->state.entities) {
        if (you == 0 || state.owner != you || m_entities.contains(state.id)) {
            continue;
        }
        if (const auto made = predicted.find(state.spawn_key);
            state.spawn_key != 0 && made != predicted.end()) {
            Replicated& replicated = registry.get<Replicated>(made->second);
            replicated.id = state.id;
            replicated.owner = state.owner;
            m_entities.insert_or_assign(state.id, made->second);
            m_spawn_ticks.erase(state.spawn_key);
            predicted.erase(made);
            ++m_stats.adopted;
            m_reconcile = true;
        } else {
            make(world, state);
            m_reconcile = true;
        }
    }
    for (const EntityState& state : sample.to->entities) {
        if (you != 0 && state.owner == you) {
            continue;
        }
        const EntityState* before = find_state(*sample.from, state.id);
        const auto found = m_entities.find(state.id);
        if (found == m_entities.end()) {
            make(world, state);
            continue;
        }
        if (controls(world, found->second)) {
            // Given up by this guest: the host's from now on.
            forget(found->second);
        }
        blend(world, found->second, before, state, sample.alpha);
    }
    std::vector<std::pair<std::uint32_t, Entity>> gone;
    for (const auto& [id, entity] : m_entities) {
        const bool mine = you != 0 && registry.get<Replicated>(entity).owner == you;
        if (find_state(mine ? view->state : *sample.to, id) == nullptr) {
            gone.emplace_back(id, entity);
        }
    }
    for (const auto& [id, entity] : gone) {
        forget(entity);
        world.destroy_entity(entity);
        m_entities.erase(id);
    }

    // Entities this guest made that the host has used the input for, and didn't make.
    for (auto it = m_spawn_ticks.begin(); it != m_spawn_ticks.end();) {
        const auto made = predicted.find(it->first);
        if (made == predicted.end()) {
            it = m_spawn_ticks.erase(it);
        } else if (view->last_input >= it->second) {
            forget(made->second);
            world.destroy_entity(made->second);
            ++m_stats.refused;
            it = m_spawn_ticks.erase(it);
        } else {
            ++it;
        }
    }

    if (m_reconcile) {
        m_reconcile = false;
        reconcile(world);
    }

    // Corrections fade.
    const auto fade = static_cast<float>(
        m_settings.smoothing_seconds > 0.0 ? std::exp(-frame_seconds / m_settings.smoothing_seconds)
                                           : 0.0);
    for (auto it = m_offsets.begin(); it != m_offsets.end();) {
        if (!registry.valid(it->first)) {
            it = m_offsets.erase(it);
            continue;
        }
        it->second = it->second * fade;
        const bool done = length(it->second) < 0.0005f;
        if (done) {
            it->second = core::Vec3{};
        }
        show(world, it->first);
        it = done ? m_offsets.erase(it) : std::next(it);
    }
    std::erase_if(m_simulated, [&](const auto& entry) { return !registry.valid(entry.first); });
}

void Replication::reconcile(World& world) {
    const GuestView* view = m_backend->guest_view();
    const std::uint32_t you = view->you;
    if (you == 0) {
        return;
    }
    Registry& registry = world.registry();

    // Those not yet the host's stay where they are: the inputs applied again move them too, so
    // they are kept aside, as bytes, and put back.
    std::vector<std::pair<Entity, std::vector<std::pair<std::uint16_t, std::vector<std::byte>>>>>
        kept;
    for (const auto [entity, replicated] : registry.view<Replicated>().each()) {
        if (replicated.id != 0 || replicated.spawn_key == 0) {
            continue;
        }
        auto& values = kept.emplace_back().second;
        kept.back().first = entity;
        for (const auto& [type, codec] : m_codecs) {
            std::vector<std::byte> bytes;
            if (codec.write(registry, entity, bytes)) {
                values.emplace_back(type, std::move(bytes));
            }
        }
    }

    // The host's, put where it had them, where they are shown now remembered.
    struct Before {
        Entity entity;
        core::Vec3 shown;
        core::Vec3 simulated;
    };
    std::vector<Before> before;
    for (const EntityState& state : view->state.entities) {
        if (state.owner != you) {
            continue;
        }
        const auto found = m_entities.find(state.id);
        if (found == m_entities.end()) {
            continue;
        }
        const core::Vec3 shown = registry.get<Transform>(found->second).position;
        const auto simulated = m_simulated.find(found->second);
        before.push_back(
            {found->second, shown, simulated != m_simulated.end() ? simulated->second : shown});
        apply(world, found->second, state);
    }
    if (on_predict) {
        for (const net_replication::Input& input : m_backend->guest_pending_inputs()) {
            on_predict(world, input.data, true);
        }
    }
    for (const auto& [entity, values] : kept) {
        for (const auto& [type, bytes] : values) {
            m_codecs.at(type).read(registry, entity, bytes);
        }
    }
    for (const Before& was : before) {
        const Entity entity = was.entity;
        const core::Vec3 now = registry.get<Transform>(entity).position;
        m_simulated.insert_or_assign(entity, now);
        const float corrected = length(was.simulated - now);
        if (corrected > 0.01f) {
            ++m_stats.corrections;
            m_stats.largest_correction = std::max(m_stats.largest_correction, corrected);
        }
        const core::Vec3 offset = was.shown - now;
        if (length(offset) > m_settings.snap_distance || m_settings.smoothing_seconds <= 0.0) {
            m_offsets.erase(entity);
        } else {
            m_offsets.insert_or_assign(entity, offset);
        }
        show(world, entity);
    }
}

void Replication::reject_input(net_transport::PeerId peer, std::string_view detail) {
    ++m_stats.inputs_rejected;
    DREAM_LOG_WARNING("Peer {}: refused {}", peer, detail);
    if (on_report) {
        on_report(anti_cheat::Report{.player = peer,
                                     .kind = anti_cheat::Kind::InvalidInput,
                                     .detail = std::string(detail)});
    }
}

Replication::Stats Replication::stats() const {
    Stats stats = m_stats;
    if (m_backend != nullptr) {
        stats.backend = m_backend->stats();
    }
    return stats;
}

} // namespace dream::runtime
