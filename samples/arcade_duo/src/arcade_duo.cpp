// Dream Arcade for two players on one network (ADR 0114, 0115). One player hosts: their game runs
// the physics, and replication sends the guest the crates and balls thirty times a second. The
// other joins, found by a search of the local network or at the address in dream.toml. The guest
// shows the others' things a little in the past, moving smoothly between states, and its own ball
// at once: a throw is an input, which the guest's game flies on its own until the host's ball
// takes its place. Scores, hits and restarts are the game's own messages. Each player scores the
// crates their own balls knock first.
//
// [duo] role = "both" plays both ends in one program, for checks: the host's world is drawn, and
// the guest's is compared with it at the end.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/game.h"
#include "dream/runtime/network.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using core::Quat;
using core::Vec3;
using core::Vec4;
using net_transport::Delivery;
using net_transport::Event;

namespace {

constexpr std::uint16_t k_default_port = 27015;
constexpr const char* k_game = "dream_arcade_duo";
// The game's own messages; replication has its channel.
constexpr std::uint8_t k_game_channel = 0;
static_assert(k_game_channel != runtime::Replication::k_channel);
constexpr std::size_t k_most_balls = 20;
constexpr std::uint16_t k_ball_kind = 1;
constexpr std::uint16_t k_flight_type = runtime::Replication::k_first_game_type;
constexpr float k_ball_radius = 0.3f;
constexpr float k_throw_speed = 20.0f;
constexpr Vec3 k_throw_lift{0.0f, 1.5f, 0.0f};
constexpr Vec3 k_gravity{0.0f, -9.81f, 0.0f};

enum class Message : std::uint8_t { Scores = 1, Restart, Hit };

enum class Role : std::uint8_t { Alone, Host, Guest, Both };

using Writer = runtime::NetWriter;
using Reader = runtime::NetReader;

// A crate worth a point to whoever's ball hits it first.
struct Target {
    bool hit = false;
};

// A thrown ball, and whose: 0 for the host, 1 for the guest.
struct Thrown {
    int owner = 0;
};

// A ball's velocity, which the host sends so a guest can fly its own ball on.
struct Flight {
    Vec3 velocity;
};

void write_flight(const Flight& flight, runtime::NetWriter& writer) {
    writer.put(flight.velocity);
}

bool read_flight(runtime::NetReader& reader, Flight& flight) {
    flight.velocity = reader.vec3();
    return reader.ok();
}

// A guest's input for one fixed step: nothing, or a throw.
struct ThrowInput {
    Vec3 origin;
    Vec3 direction;
    std::uint32_t key = 0;
};

std::vector<std::byte> write_throw(const ThrowInput& input) {
    Writer writer;
    writer.put(input.origin).put(input.direction).put(input.key);
    return std::move(writer.buffer());
}

std::optional<ThrowInput> read_throw(std::span<const std::byte> bytes) {
    if (bytes.empty()) {
        return std::nullopt;
    }
    Reader reader(bytes);
    ThrowInput input;
    input.origin = reader.vec3();
    input.direction = reader.vec3();
    input.key = reader.get<std::uint32_t>();
    if (!reader.ok() || !reader.at_end()) {
        return std::nullopt;
    }
    return input;
}

Vec3 throw_velocity(Vec3 direction) {
    return direction * k_throw_speed + k_throw_lift;
}

core::Result<void> read_target(runtime::ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({}); !known.has_value()) {
        return known;
    }
    context.world.registry().emplace<Target>(context.entity);
    return {};
}

// One end's world.
struct Side {
    std::unique_ptr<runtime::World> world;
};

class ArcadeDuo final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        const std::string role(config.get_string("duo.role").value_or(""));
        m_address = std::string(config.get_string("duo.address").value_or(""));
        m_bind = std::string(config.get_string("duo.bind").value_or(""));
        m_port = static_cast<std::uint16_t>(config.get_int("duo.port").value_or(k_default_port));
        m_scripted = config.get_bool("duo.scripted").value_or(false);

        for (core::Result<void> ready :
             {m_renderer.initialize(app), m_physics.initialize(app), m_audio.initialize(app),
              m_host_network.initialize(app), m_guest_network.initialize(app),
              m_host_replication.initialize(app, m_host_network),
              m_guest_replication.initialize(app, m_guest_network)}) {
            if (!ready.has_value()) {
                return ready;
            }
        }
        if (core::Result<void> ready = m_interface.initialize(app, m_renderer);
            !ready.has_value()) {
            return ready;
        }
        app.scenes().register_component("target", &read_target);
        m_step_seconds = app.fixed_step_seconds();
        set_up_replication();
        if (core::Result<void> loaded = load_interface(app); !loaded.has_value()) {
            return loaded;
        }
        m_contacts = app.events().subscribe<runtime::Contact3D>(
            [this](const runtime::Contact3D& contact) { on_contact(contact); });
        m_ui_events = app.events().subscribe<runtime::UiEventPublished>(
            [this, &app](const runtime::UiEventPublished& published) {
                on_ui_event(app, published.event);
            });
        // The host's world is the lobby's backdrop too.
        if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
            return restarted;
        }

        if (!m_host_network.available()) {
            set_status("This build has no network: throw on your own");
        } else if (role == "host") {
            start_hosting();
        } else if (role == "join") {
            start_joining();
        } else if (role == "both") {
            start_hosting();
            m_role = Role::Both;
            connect_guest(m_bind.empty() ? "127.0.0.1" : m_bind, m_host_network.port());
        } else if (!role.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("[duo] role must be host, join or both, not '{}'", role)};
        }
        return {};
    }

    void on_fixed_update(runtime::App& /*app*/, double step_seconds) override {
        m_simulated_seconds += step_seconds;
        if (m_role != Role::Guest) {
            runtime::World& world = *m_host.world;
            m_host_replication.host_apply_inputs(world);
            m_physics.step(static_cast<float>(step_seconds));
            // Where the step left them, rather than where the last frame showed them.
            m_physics.update_transforms(1.0f);
            for (const auto [entity, flight] : world.registry().view<Flight>().each()) {
                if (const auto state = m_physics.body_state(entity)) {
                    flight.velocity = state->linear_velocity;
                }
            }
            m_host_replication.host_send_state(world);
        }
        if (m_guest.world != nullptr && m_guest_replication.role() == runtime::Replication::Role::Guest) {
            const std::vector<std::byte> input =
                m_guest_throw.has_value() ? write_throw(*m_guest_throw) : std::vector<std::byte>{};
            m_guest_throw.reset();
            m_guest_replication.guest_step(*m_guest.world, input);
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto delta = static_cast<float>(time.delta_seconds);
        m_sound_cooldown = std::max(m_sound_cooldown - delta, 0.0f);
        m_interface.update(app, delta);

        m_host_network.update();
        m_guest_network.update();
        if (m_host.world != nullptr) {
            m_host_replication.update(*m_host.world, time.delta_seconds);
        }
        if (m_guest.world != nullptr) {
            m_guest_replication.update(*m_guest.world, time.delta_seconds);
        }
        for (const Event& event : m_host_network.events()) {
            on_host_event(app, event);
        }
        for (const Event& event : m_guest_network.events()) {
            on_guest_event(app, event);
        }
        search_again(delta);

        if (m_scripted) {
            run_script(app);
        } else if (app.input().was_pressed("throw") && !m_interface.wants_pointer() &&
                   !m_lobby_shown) {
            const auto pointer = app.input().pointer_position();
            throw_from(app, pointer.x, pointer.y);
        }

        if (m_role != Role::Guest) {
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            m_host.world->update_transforms();
        }
        if (m_guest.world != nullptr) {
            m_guest.world->update_transforms();
        }
        show_scores();
        m_audio.update(&shown());
        if (m_script_done) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(shown(), commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        m_physics.attach(nullptr);
        const net_transport::PeerId peer =
            m_guest_network.peers().empty() ? 0 : m_guest_network.peers().front();
        const runtime::Replication::Stats host = m_host_replication.stats();
        const runtime::Replication::Stats guest = m_guest_replication.stats();
        const std::string report = std::format(
            "duo: peers={} states={} crates_match={} scores={}:{} balls={} adopted={} refused={} "
            "corrections={} largest_correction={:.2f} state_bytes_per_second={:.0f} round_trip_ms={:.0f}",
            m_host_network.peers().size(), guest.backend.states_received,
            m_crates_match ? "yes" : "no", m_scores[0], m_scores[1], m_guest_balls, guest.adopted,
            guest.refused, guest.corrections, guest.largest_correction,
            m_simulated_seconds > 0.0
                ? static_cast<double>(host.backend.state_bytes_sent) / m_simulated_seconds
                : 0.0,
            m_guest_network.stats(peer).round_trip_ms);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
        m_host_replication.stop();
        m_guest_replication.stop();
        m_host_network.close();
        m_guest_network.close();
    }

private:
    void set_up_replication() {
        for (runtime::Replication* replication : {&m_host_replication, &m_guest_replication}) {
            replication->add_component<Flight>(
                k_flight_type, runtime::Replication::ComponentCodec<Flight>{.write = &write_flight,
                                                                            .read = &read_flight});
        }
        // The host makes a guest's ball from its throw.
        m_host_replication.on_input = [this](runtime::World& /*world*/, net_transport::PeerId peer,
                                             std::span<const std::byte> bytes) {
            if (const std::optional<ThrowInput> input = read_throw(bytes)) {
                spawn_ball(input->origin, input->direction, 1, peer, input->key);
            }
        };
        // The guest makes its ball at once, and flies the balls it threw until the host's arrive,
        // and after, from where the host had them.
        m_guest_replication.on_predict = [this](runtime::World& world,
                                                std::span<const std::byte> bytes, bool replaying) {
            const std::optional<ThrowInput> input = read_throw(bytes);
            if (input.has_value() && !replaying) {
                const runtime::Entity ball = make_ball(world);
                world.registry().get<runtime::Transform>(ball).position =
                    input->origin + input->direction * 1.5f;
                world.registry().emplace<Flight>(ball, Flight{throw_velocity(input->direction)});
                m_guest_replication.predict_spawn(world, ball, input->key, k_ball_kind);
                if (m_role == Role::Guest) {
                    m_audio.play(m_throw_sound, audio::PlayDesc{.volume = 0.7f});
                }
            }
            fly_own_balls(world, static_cast<float>(m_step_seconds));
        };
        // Balls the guest sees for the first time, thrown by the host.
        m_guest_replication.on_spawn = [this](runtime::World& world, runtime::Entity entity,
                                              std::uint16_t kind) {
            if (kind == k_ball_kind) {
                world.registry().emplace_or_replace<runtime::MeshRenderer>(
                    entity, m_ball, Vec4{1.0f, 0.5f, 0.1f, 1.0f});
                ++m_guest_balls;
            }
        };
    }

    // A thrown ball's flight, as the physics would fly it, but for what it hits: it bounces off
    // the ground, stops when it has stopped, and the host's own state corrects the rest.
    void fly_own_balls(runtime::World& world, float step) {
        runtime::Registry& registry = world.registry();
        for (const auto [entity, flight, transform] :
             registry.view<Flight, runtime::Transform>().each()) {
            // A ball that has stopped is resting on something the flight doesn't know of.
            const Vec3 v = flight.velocity;
            if (!m_guest_replication.controls(world, entity) || v.x * v.x + v.y * v.y + v.z * v.z < 1.0f) {
                continue;
            }
            flight.velocity = (flight.velocity + k_gravity * step) * (1.0f / (1.0f + 0.05f * step));
            transform.position = transform.position + flight.velocity * step;
            if (transform.position.y < k_ball_radius) {
                transform.position.y = k_ball_radius;
                flight.velocity.y = -flight.velocity.y * 0.3f;
            }
        }
    }

    // Marks the scene's moving things for replication, numbered alike on both ends.
    static void mark_replicated(runtime::World& world) {
        runtime::Registry& registry = world.registry();
        for (const auto [entity, body] : registry.view<runtime::RigidBody3D>().each()) {
            if (body.desc.motion == physics3d::MotionType::Dynamic) {
                registry.emplace_or_replace<runtime::Replicated>(entity);
            }
        }
        runtime::Replication::number_by_name(world);
    }

    core::Result<void> load_interface(runtime::App& app) {
        ui::GameUi& ui = m_interface.ui();
        for (const char* font : {"assets:/fonts/LatoLatin-Regular.ttf",
                                 "assets:/fonts/LatoLatin-Bold.ttf"}) {
            if (core::Result<void> loaded = ui.load_font(font); !loaded.has_value()) {
                return loaded;
            }
        }
        core::Result<ui::DocumentHandle> hud = ui.load_document("assets:/ui/duo_hud.rml");
        if (!hud.has_value()) {
            return hud.error();
        }
        core::Result<ui::DocumentHandle> lobby = ui.load_document("assets:/ui/duo_lobby.rml");
        if (!lobby.has_value()) {
            return lobby.error();
        }
        m_hud = hud.value();
        m_lobby = lobby.value();
        ui.show(m_hud);
        show_lobby(!m_scripted);

        for (auto [name, sound] : {std::pair{"throw", &m_throw_sound}, std::pair{"hit", &m_hit_sound},
                                   std::pair{"click", &m_click_sound}}) {
            core::Result<runtime::AssetRef<runtime::SoundAsset>> loaded =
                app.assets().load<runtime::SoundAsset>(std::format("assets:/sounds/{}.wav", name));
            if (!loaded.has_value()) {
                return loaded.error();
            }
            *sound = std::move(loaded).value();
        }
        core::Result<runtime::AssetRef<runtime::ModelAsset>> ball =
            app.assets().load<runtime::ModelAsset>("assets:/models/ball.glb");
        if (!ball.has_value()) {
            return ball.error();
        }
        m_ball = std::move(ball).value();
        return {};
    }

    runtime::World& shown() {
        return m_role == Role::Guest ? *m_guest.world : *m_host.world;
    }

    void show_lobby(bool shown) {
        m_lobby_shown = shown;
        if (shown) {
            m_interface.ui().show(m_lobby);
        } else {
            m_interface.ui().hide(m_lobby);
        }
    }

    void set_status(const std::string& text) {
        DREAM_LOG_INFO("{}", text);
        (void)m_interface.ui().set_text(m_lobby, "status", text);
        (void)m_interface.ui().set_text(m_hud, "hint", text);
    }

    core::Result<void> load(runtime::App& app, Side& side) {
        core::Result<std::unique_ptr<runtime::World>> world =
            app.scenes().load("assets:/scenes/range.toml");
        if (!world.has_value()) {
            return world.error();
        }
        side.world = std::move(world).value();
        mark_replicated(*side.world);
        return {};
    }

    core::Result<void> restart_host(runtime::App& app) {
        // The physics leave the old world before it goes.
        m_physics.attach(nullptr);
        if (core::Result<void> loaded = load(app, m_host); !loaded.has_value()) {
            return loaded;
        }
        m_physics.attach(m_host.world.get());
        m_thrown.clear();
        m_scores = {0, 0};
        DREAM_LOG_INFO("A new round");
        // Guests jump to the new world, rather than see the crates fly back.
        m_host_replication.host_restart();
        if (!m_host_network.peers().empty()) {
            send_scores();
        }
        return {};
    }

    void start_hosting() {
        const core::Result<void> hosting = m_host_network.host(net_transport::HostDesc{
            .address = m_bind, .port = m_port, .max_peers = 1, .game = k_game});
        if (!hosting.has_value()) {
            set_status(std::format("Couldn't host: {}", hosting.error().message));
            return;
        }
        m_role = Role::Host;
        m_host_replication.start_host(
            static_cast<std::uint16_t>(std::lround(1.0 / m_step_seconds)));
        show_lobby(false);
        set_status(std::format("Waiting for a player on port {}", m_host_network.port()));
    }

    void start_joining() {
        m_role = Role::Alone;
        // Without an address, it searches until a host answers.
        m_joining = m_address.empty();
        if (!m_address.empty()) {
            connect_guest(m_address, m_port);
            return;
        }
        set_status("Looking for a match on this network");
        m_search_wait = 0.0f;
    }

    void search_again(float delta) {
        if (!m_joining || m_guest_peer != 0) {
            return;
        }
        m_search_wait -= delta;
        if (m_search_wait <= 0.0f) {
            m_search_wait = 1.0f;
            if (const core::Result<void> searched =
                    m_guest_network.search(net_transport::SearchDesc{.port = m_port, .game = k_game});
                !searched.has_value()) {
                set_status(std::format("Couldn't search: {}", searched.error().message));
                m_joining = false;
            }
        }
    }

    void connect_guest(const std::string& address, std::uint16_t port) {
        const core::Result<net_transport::PeerId> peer = m_guest_network.connect(
            net_transport::ConnectDesc{.address = address, .port = port});
        if (!peer.has_value()) {
            set_status(std::format("Couldn't join: {}", peer.error().message));
            return;
        }
        m_guest_peer = peer.value();
        set_status(std::format("Joining {}", address));
    }

    void on_host_event(runtime::App& app, const Event& event) {
        switch (event.kind) {
        case Event::Kind::Connected:
            set_status("Two players: knock the crates down first");
            send_scores();
            break;
        case Event::Kind::Disconnected:
            set_status("The other player left");
            break;
        case Event::Kind::Received: {
            if (event.channel != k_game_channel) {
                break;
            }
            Reader reader(event.data);
            if (reader.get<Message>() == Message::Restart) {
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
            }
            break;
        }
        case Event::Kind::Found:
            break;
        }
    }

    void on_guest_event(runtime::App& app, const Event& event) {
        switch (event.kind) {
        case Event::Kind::Found:
            if (m_joining && m_guest_peer == 0) {
                connect_guest(event.address, event.port);
            }
            break;
        case Event::Kind::Connected:
            m_joining = false;
            if (core::Result<void> loaded = load(app, m_guest); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
                return;
            }
            m_guest_replication.start_guest(event.peer);
            if (m_role != Role::Both) {
                m_role = Role::Guest;
                m_physics.attach(nullptr);
                show_lobby(false);
                set_status("Joined: knock the crates down first");
            }
            break;
        case Event::Kind::Disconnected:
            m_guest_peer = 0;
            m_guest_replication.stop();
            if (m_role == Role::Guest) {
                m_role = Role::Alone;
                m_guest.world.reset();
                // A fresh round of the player's own.
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
                show_lobby(true);
                set_status("The host left");
            } else if (m_role != Role::Both) {
                set_status(m_address.empty() ? "Looking for a match on this network"
                                             : "No host answered there");
            }
            break;
        case Event::Kind::Received:
            if (event.channel == k_game_channel) {
                on_guest_message(event);
            }
            break;
        }
    }

    void on_guest_message(const Event& event) {
        Reader reader(event.data);
        switch (reader.get<Message>()) {
        case Message::Scores: {
            const auto host = reader.get<std::int32_t>();
            const auto guest = reader.get<std::int32_t>();
            if (reader.ok() && m_role == Role::Guest) {
                m_scores = {host, guest};
            }
            break;
        }
        case Message::Hit: {
            const Vec3 point = reader.vec3();
            if (reader.ok() && m_role == Role::Guest) {
                play_hit(point);
            }
            break;
        }
        case Message::Restart:
            break;
        }
    }

    runtime::Entity make_ball(runtime::World& world) {
        const runtime::Entity ball = world.create_entity();
        world.registry().get<runtime::Transform>(ball).scale =
            Vec3{k_ball_radius, k_ball_radius, k_ball_radius};
        world.registry().emplace<runtime::MeshRenderer>(ball, m_ball, Vec4{1.0f, 0.5f, 0.1f, 1.0f});
        return ball;
    }

    // A throw where the player aimed: the host's own, or the guest's, sent to the host.
    void throw_from(runtime::App& app, float x, float y) {
        const bool guest = m_role == Role::Guest;
        const std::optional<runtime::CameraRay> ray =
            runtime::camera_ray(guest ? *m_guest.world : *m_host.world, app.surface_size(), {x, y});
        if (!ray.has_value()) {
            return;
        }
        if (guest) {
            guest_throw(ray->origin, ray->direction);
        } else {
            spawn_ball(ray->origin, ray->direction, 0, 0, 0);
        }
    }

    // A guest's throw, made on the next fixed step and sent with that step's input.
    void guest_throw(Vec3 origin, Vec3 direction) {
        if (m_guest_replication.role() != runtime::Replication::Role::Guest) {
            return;
        }
        m_guest_throw = ThrowInput{origin, direction, m_guest_replication.reserve_spawn_key()};
    }

    // A ball in the host's world: `scorer` is whose score its hits count for, 0 for the host and
    // 1 for the guest, and `owner` and `key` the guest it came from, and its number for it.
    void spawn_ball(Vec3 origin, Vec3 direction, int scorer, net_transport::PeerId owner,
                    std::uint32_t key) {
        runtime::Registry& registry = m_host.world->registry();
        const runtime::Entity ball = make_ball(*m_host.world);
        registry.get<runtime::Transform>(ball).position = origin + direction * 1.5f;
        registry.emplace<Thrown>(ball, Thrown{scorer});
        registry.emplace<runtime::Replicated>(
            ball, runtime::Replicated{.owner = owner, .spawn_key = key, .kind = k_ball_kind});
        registry.emplace<Flight>(ball, Flight{throw_velocity(direction)});

        runtime::RigidBody3D body;
        body.desc.shape = physics3d::SphereShape{k_ball_radius};
        body.desc.mass = 3.0f;
        body.desc.restitution = 0.3f;
        body.desc.linear_velocity = throw_velocity(direction);
        body.desc.continuous_collision = true;
        registry.emplace<runtime::RigidBody3D>(ball, body);
        if (m_role != Role::Both || scorer == 0) {
            m_audio.play(m_throw_sound, audio::PlayDesc{.volume = 0.7f});
        }
        // Keeps the newest few, so throwing forever doesn't slow the game.
        m_thrown.push_back(ball);
        if (m_thrown.size() > k_most_balls) {
            m_host.world->destroy_entity(m_thrown.front());
            m_thrown.pop_front();
        }
    }

    void on_contact(const runtime::Contact3D& contact) {
        if (contact.kind != physics3d::ContactEvent::Kind::Began || m_host.world == nullptr ||
            m_role == Role::Guest) {
            return;
        }
        runtime::Registry& registry = m_host.world->registry();
        const auto ball_of = [&](runtime::Entity entity) -> const Thrown* {
            return registry.valid(entity) ? registry.try_get<Thrown>(entity) : nullptr;
        };
        const Thrown* const thrown = ball_of(contact.a) != nullptr ? ball_of(contact.a)
                                                                   : ball_of(contact.b);
        if (thrown == nullptr) {
            return;
        }
        const runtime::Entity other = ball_of(contact.a) != nullptr ? contact.b : contact.a;
        if (registry.valid(other)) {
            if (Target* const target = registry.try_get<Target>(other);
                target != nullptr && !target->hit) {
                target->hit = true;
                ++m_scores[static_cast<std::size_t>(thrown->owner)];
                send_scores();
            }
        }
        if (m_sound_cooldown <= 0.0f) {
            play_hit(contact.point);
            m_host_network.send_to_all(k_game_channel, Delivery::Unreliable,
                                       Writer().put(Message::Hit).put(contact.point).bytes());
        }
    }

    void play_hit(Vec3 point) {
        // Many contacts can begin in one step; a short pause keeps them from piling up.
        m_audio.play_at(m_hit_sound, point,
                        audio::PlayDesc{.min_distance = 4.0f, .max_distance = 40.0f});
        m_sound_cooldown = 0.06f;
    }

    void send_scores() {
        m_host_network.send_to_all(
            k_game_channel, Delivery::Reliable,
            Writer().put(Message::Scores).put(m_scores[0]).put(m_scores[1]).bytes());
    }

    void show_scores() {
        const std::size_t mine = m_role == Role::Guest ? 1 : 0;
        const std::array<std::int32_t, 2> shown_scores{m_scores[mine], m_scores[1 - mine]};
        if (shown_scores != m_shown_scores) {
            m_shown_scores = shown_scores;
            (void)m_interface.ui().set_text(m_hud, "score", std::to_string(shown_scores[0]));
            (void)m_interface.ui().set_text(m_hud, "other", std::to_string(shown_scores[1]));
        }
    }

    void on_ui_event(runtime::App& app, const ui::UiEvent& event) {
        if (event.kind != ui::UiEvent::Kind::Click) {
            return;
        }
        m_audio.play(m_click_sound, audio::PlayDesc{.bus = audio::Bus::Interface});
        if (event.element_id == "host") {
            start_hosting();
        } else if (event.element_id == "join") {
            start_joining();
        } else if (event.element_id == "alone") {
            show_lobby(false);
        } else if (event.element_id == "restart") {
            if (m_role == Role::Guest) {
                if (m_guest_peer != 0) {
                    (void)m_guest_network.send(m_guest_peer, k_game_channel, Delivery::Reliable,
                                               Writer().put(Message::Restart).bytes());
                }
            } else if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                DREAM_LOG_ERROR("{}", restarted.error().message);
            }
        }
    }

    // Both ends throw at fixed times, and the guest's crates are compared with the host's once
    // they have settled.
    void run_script(runtime::App& app) {
        const auto at = [this](double seconds) {
            return m_script_seconds < seconds && m_simulated_seconds >= seconds;
        };
        const platform::SurfaceSize size = app.surface_size();
        const float middle_x = 0.5f * static_cast<float>(size.width);
        const float aim_y = 0.6f * static_cast<float>(size.height);
        if (m_guest.world != nullptr && (at(0.8) || at(1.6))) {
            if (const std::optional<runtime::CameraRay> ray = runtime::camera_ray(
                    *m_guest.world, size, {middle_x, aim_y});
                ray.has_value()) {
                guest_throw(ray->origin, ray->direction);
            }
        }
        if (at(1.2)) {
            // The host's at the left tower, aimed high, since the ball drops on the way.
            const Vec3 camera{0.0f, 3.5f, 12.0f};
            const Vec3 to = Vec3{-3.0f, 2.8f, -1.0f} - camera;
            spawn_ball(camera, to * (1.0f / std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z)), 0,
                       0, 0);
        }
        if (at(7.0)) {
            m_crates_match = crates_match();
            m_script_done = true;
        }
        m_script_seconds = m_simulated_seconds;
    }

    // Whether the guest sees every crate where the host has it.
    bool crates_match() {
        if (m_guest.world == nullptr) {
            return false;
        }
        int crates = 0;
        for (const auto [host_entity, replicated, target, transform] :
             m_host.world->registry()
                 .view<runtime::Replicated, Target, runtime::Transform>()
                 .each()) {
            ++crates;
            const std::uint32_t id = replicated.id;
            const runtime::Entity guest = m_guest_replication.find(id);
            if (!m_guest.world->registry().valid(guest)) {
                DREAM_LOG_ERROR("The guest has no crate {}", id);
                return false;
            }
            const Vec3 a = transform.position;
            const Vec3 b = m_guest.world->registry().get<runtime::Transform>(guest).position;
            const Vec3 apart = a - b;
            if (apart.x * apart.x + apart.y * apart.y + apart.z * apart.z > 0.05f * 0.05f) {
                DREAM_LOG_ERROR("Crate {} is at ({}, {}, {}) for the host, but ({}, {}, {}) for "
                                "the guest",
                                id, a.x, a.y, a.z, b.x, b.y, b.z);
                return false;
            }
        }
        return crates > 0;
    }

    // Declared before the interfaces, which must be destroyed first.
    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::Audio m_audio;
    runtime::UserInterface m_interface;
    // One end each; a program uses both only with [duo] role = "both".
    runtime::Network m_host_network;
    runtime::Network m_guest_network;
    runtime::Replication m_host_replication;
    runtime::Replication m_guest_replication;

    Side m_host;
    Side m_guest;
    runtime::AssetRef<runtime::ModelAsset> m_ball;
    runtime::AssetRef<runtime::SoundAsset> m_throw_sound;
    runtime::AssetRef<runtime::SoundAsset> m_hit_sound;
    runtime::AssetRef<runtime::SoundAsset> m_click_sound;
    runtime::Subscription m_contacts;
    runtime::Subscription m_ui_events;
    ui::DocumentHandle m_hud;
    ui::DocumentHandle m_lobby;
    std::deque<runtime::Entity> m_thrown;

    std::string m_address;
    std::string m_bind;
    std::uint16_t m_port = k_default_port;
    Role m_role = Role::Alone;
    net_transport::PeerId m_guest_peer = 0;
    std::array<std::int32_t, 2> m_scores{0, 0};
    std::array<std::int32_t, 2> m_shown_scores{-1, -1};
    std::optional<ThrowInput> m_guest_throw;
    int m_guest_balls = 0;
    double m_step_seconds = 1.0 / 60.0;
    double m_simulated_seconds = 0.0;
    double m_script_seconds = 0.0;
    std::int64_t m_frames = 0;
    float m_search_wait = 0.0f;
    float m_sound_cooldown = 0.0f;
    bool m_joining = false;
    bool m_lobby_shown = false;
    bool m_scripted = false;
    bool m_script_done = false;
    bool m_crates_match = false;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ArcadeDuo>();
}
