// Dream Arcade for two players over a network (ADR 0114, 0115, 0117). The host's game runs the
// physics, and replication sends the guests the crates and balls thirty times a second. Either one
// player hosts and the other joins, found by a search of the local network or at an address, or
// both join a dedicated server, dream_arcade_duo_server, which hosts without a player of its own.
// A guest shows the others' things a little in the past, moving smoothly between states, and its
// own ball at once: a throw is an input, which the guest's game flies on its own until the host's
// ball takes its place. Scores, hits and restarts are the game's own messages. Each player has a
// seat, 0 or 1, and scores the crates their own balls knock first.
//
// [duo] role chooses what a program does at the start: "host", "join", or "server", as the server
// build's [server.duo] has it. For checks, scripted, a program can also play more than one end:
// "both" is a host and a guest, "server_and_guests" a server and two guests, each compared with
// the server's world at the end, and "guests" two guests that join the server at [duo] address,
// compared with each other.
//
// Online (ADR 0119), "Play online" asks the project's online services for a match, and joins the
// dedicated server matchmaking gives, checking it by the key matchmaking gives with it. A server
// offers itself to matchmaking, at [duo] public_address, as players reach it. [duo] online = true
// has the checks' guests find their server that way too.

#include "dream/core/json_text.h"
#include "dream/core/log.h"
#include "dream/runtime/anti_cheat.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/game.h"
#include "dream/runtime/network.h"
#include "dream/runtime/online_services.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <charconv>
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
#include <span>
#include <string>
#include <string_view>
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
// What matchmaking calls this game's matches.
constexpr std::string_view k_mode = "duo";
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
constexpr std::size_t k_seats = 2;
// A player throws at most once in this many seconds. The host allows two at once, for throws a
// bad network brings together, and refuses the rest (ADR 0121).
constexpr double k_throw_seconds = 0.25;
constexpr double k_throws_banked = 2.0;
// How far from the camera's eye a throw may start: a guest throws from where it sees.
constexpr float k_eye_reach = 0.25f;
// The longest reason a kicked player is told.
constexpr std::size_t k_longest_reason = 200;

enum class Message : std::uint8_t { Scores = 1, Restart, Hit, Kicked };

// What this program is: practising alone, a host that plays too, a guest, or a server without a
// player of its own; and for checks, several of those in one program.
enum class Role : std::uint8_t { Alone, Host, Guest, Server, Both, ServerAndGuests, Guests };

using Writer = runtime::NetWriter;
using Reader = runtime::NetReader;

// A crate worth a point to whoever's ball hits it first.
struct Target {
    bool hit = false;
};

// A thrown ball, and whose seat scores its hits.
struct Thrown {
    int seat = 0;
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

Vec3 normalized(Vec3 v) {
    return v * (1.0f / std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
}

// Where the players' camera is in a world, and where it looks: every throw starts at its eye.
std::pair<Vec3, Vec3> view_of(runtime::World& world) {
    const auto cameras = world.registry().view<runtime::Camera, runtime::Transform>();
    if (cameras.begin() == cameras.end()) {
        return {Vec3{0.0f, 3.5f, 12.0f}, Vec3{0.0f, 0.0f, -1.0f}};
    }
    const runtime::Transform& transform = cameras.get<runtime::Transform>(*cameras.begin());
    return {transform.position, core::rotate(transform.rotation, Vec3{0.0f, 0.0f, -1.0f})};
}

// Why the host refuses a guest's throw, or nothing for one a player could make: the host never
// trusts a guest, which may have been changed to cheat (ADR 0121).
std::optional<std::string_view> throw_problem(const ThrowInput& input, Vec3 eye, Vec3 forward) {
    for (const float value : {input.origin.x, input.origin.y, input.origin.z, input.direction.x,
                              input.direction.y, input.direction.z}) {
        if (!std::isfinite(value)) {
            return "a throw with numbers that aren't numbers";
        }
    }
    const float length = dot(input.direction, input.direction);
    if (length < 0.98f || length > 1.02f) {
        return "a throw faster or slower than any";
    }
    if (dot(input.direction, forward) < 0.5f) {
        return "a throw away from the crates";
    }
    const Vec3 apart = input.origin - eye;
    if (dot(apart, apart) > k_eye_reach * k_eye_reach) {
        return "a throw from where the player isn't";
    }
    return std::nullopt;
}

core::Result<void> read_target(runtime::ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({}); !known.has_value()) {
        return known;
    }
    context.world.registry().emplace<Target>(context.entity);
    return {};
}

// "host", "host:port" or "[v6 address]:port", and the port given or `port`.
std::pair<std::string, std::uint16_t> split_address(std::string_view text, std::uint16_t port) {
    const std::size_t colon = text.rfind(':');
    const bool bracketed = !text.empty() && text.front() == '[';
    if (colon == std::string_view::npos ||
        (!bracketed && text.find(':') != colon) ||
        (bracketed && (colon == 0 || text[colon - 1] != ']'))) {
        return {std::string(text), port};
    }
    std::uint16_t given = 0;
    const std::string_view number = text.substr(colon + 1);
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), given);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || given == 0) {
        return {std::string(text), port};
    }
    std::string_view host = text.substr(0, colon);
    if (bracketed) {
        host = host.substr(1, host.size() - 2);
    }
    return {std::string(host), given};
}

// One end's world.
struct Side {
    std::unique_ptr<runtime::World> world;
};

// A guest: its connection, its replication and its world. A program has two, though it plays both
// only in checks.
struct GuestEnd {
    runtime::Network network;
    runtime::Replication replication;
    Side side;
    net_transport::PeerId host = 0;
    std::optional<ThrowInput> next_throw;
    // When it may throw again, in the program's simulated seconds.
    double next_throw_at = 0.0;
    // Why the host disconnected it, if it did.
    std::string kicked;
    // Its seat, as the host's scores tell it.
    int seat = 1;
    // The others' balls it has seen.
    int balls = 0;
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
        m_online_play = config.get_bool("duo.online").value_or(false);
        m_public_address = std::string(config.get_string("duo.public_address").value_or(""));
        m_server_id = std::string(config.get_string("duo.server_id").value_or(""));
        m_cheat = config.get_bool("duo.cheat").value_or(false);

        for (core::Result<void> ready :
             {m_renderer.initialize(app), m_physics.initialize(app), m_audio.initialize(app),
              m_host_network.initialize(app), m_guests[0].network.initialize(app),
              m_guests[1].network.initialize(app),
              m_host_replication.initialize(app, m_host_network),
              m_guests[0].replication.initialize(app, m_guests[0].network),
              m_guests[1].replication.initialize(app, m_guests[1].network)}) {
            if (!ready.has_value()) {
                return ready;
            }
        }
        if (core::Result<void> ready = m_interface.initialize(app, m_renderer);
            !ready.has_value()) {
            return ready;
        }
        if (core::Result<void> ready = m_anti_cheat.initialize(app, m_host_network);
            !ready.has_value()) {
            return ready;
        }
        m_anti_cheat.watch(m_host_replication);
        // Tell a player why before the disconnect, which comes after what was sent reliably.
        m_anti_cheat.on_kick = [this](net_transport::PeerId peer, std::string_view reason) {
            Writer writer;
            writer.put(Message::Kicked);
            const std::string_view told = reason.substr(0, k_longest_reason);
            const auto* bytes = reinterpret_cast<const std::byte*>(told.data());
            writer.buffer().insert(writer.buffer().end(), bytes, bytes + told.size());
            (void)m_host_network.send(peer, k_game_channel, net_transport::Delivery::Reliable,
                                      writer.bytes());
        };
        // Each end of the program is a player of its own, with a device id of its own.
        for (core::Result<void> ready :
             {m_server_online.initialize(app, "online_device_server.txt"),
              m_online[0].initialize(app, "online_device.txt"),
              m_online[1].initialize(app, "online_device_2.txt")}) {
            if (!ready.has_value()) {
                return ready;
            }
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

        const std::string local = m_bind.empty() ? std::string("127.0.0.1") : m_bind;
        if (!m_host_network.available()) {
            set_status("This build has no network: throw on your own");
            if (role == "server") {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   "A server needs a net_transport module"};
            }
        } else if (role == "host") {
            start_hosting(Role::Host);
        } else if (role == "join") {
            start_joining(m_address);
        } else if (role == "server") {
            if (start_hosting(Role::Server)) {
                offer_server();
            }
        } else if (role == "both") {
            if (!start_hosting(Role::Host)) {
                return {};
            }
            m_role = Role::Both;
            connect_guest(m_guests[0], local, m_host_network.port());
        } else if (role == "server_and_guests") {
            if (!start_hosting(Role::Server)) {
                return {};
            }
            m_role = Role::ServerAndGuests;
            if (m_online_play) {
                offer_server();
                find_online_matches();
            } else {
                for (GuestEnd& guest : m_guests) {
                    connect_guest(guest, local, m_host_network.port());
                }
            }
        } else if (role == "guests") {
            m_role = Role::Guests;
            m_physics.attach(nullptr);
            if (m_online_play) {
                find_online_matches();
            } else {
                const auto [address, port] =
                    split_address(m_address.empty() ? "127.0.0.1" : m_address, m_port);
                for (GuestEnd& guest : m_guests) {
                    connect_guest(guest, address, port);
                }
            }
        } else if (!role.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("[duo] role must be host, join, server, both, "
                                           "server_and_guests or guests, not '{}'",
                                           role)};
        }
        return {};
    }

    void on_fixed_update(runtime::App& /*app*/, double step_seconds) override {
        m_simulated_seconds += step_seconds;
        for (double& banked : m_throws_banked) {
            banked = std::min(k_throws_banked, banked + step_seconds / k_throw_seconds);
        }
        cheat_on_step();
        if (runs_host_world()) {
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
        for (GuestEnd& guest : m_guests) {
            if (guest.side.world != nullptr &&
                guest.replication.role() == runtime::Replication::Role::Guest) {
                const std::vector<std::byte> input =
                    guest.next_throw.has_value() ? write_throw(*guest.next_throw)
                                                 : std::vector<std::byte>{};
                guest.next_throw.reset();
                guest.replication.guest_step(*guest.side.world, input);
            }
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto delta = static_cast<float>(time.delta_seconds);
        m_sound_cooldown = std::max(m_sound_cooldown - delta, 0.0f);
        m_interface.update(app, delta);

        m_host_network.update();
        for (GuestEnd& guest : m_guests) {
            guest.network.update();
        }
        if (m_host.world != nullptr) {
            m_host_replication.update(*m_host.world, time.delta_seconds);
        }
        for (GuestEnd& guest : m_guests) {
            if (guest.side.world != nullptr) {
                guest.replication.update(*guest.side.world, time.delta_seconds);
            }
        }
        for (const Event& event : m_host_network.events()) {
            on_host_event(app, event);
        }
        m_anti_cheat.update();
        for (GuestEnd& guest : m_guests) {
            for (const Event& event : guest.network.events()) {
                on_guest_event(app, guest, event);
            }
        }
        search_again(delta);
        update_online();

        if (m_scripted) {
            run_script(app);
        } else if (app.input().was_pressed("throw") && !m_interface.wants_pointer() &&
                   !m_lobby_shown && m_role != Role::Server) {
            const auto pointer = app.input().pointer_position();
            throw_from(app, pointer.x, pointer.y);
        }

        if (runs_host_world()) {
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            m_host.world->update_transforms();
        }
        for (GuestEnd& guest : m_guests) {
            if (guest.side.world != nullptr) {
                guest.side.world->update_transforms();
            }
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
        GuestEnd& first = m_guests[0];
        const runtime::Replication::Stats host = m_host_replication.stats();
        runtime::Replication::Stats guests = first.replication.stats();
        const runtime::Replication::Stats second = m_guests[1].replication.stats();
        guests.adopted += second.adopted;
        guests.refused += second.refused;
        guests.corrections += second.corrections;
        guests.largest_correction = std::max(guests.largest_correction, second.largest_correction);
        // Those connected to the host, or for guests alone, the guests connected.
        const std::size_t peers =
            m_role == Role::Guests
                ? static_cast<std::size_t>(std::ranges::count_if(
                      m_guests, [](const GuestEnd& guest) { return guest.host != 0; }))
                : m_host_network.peers().size();
        const int balls = m_role == Role::ServerAndGuests || m_role == Role::Guests
                              ? std::min(first.balls, m_guests[1].balls)
                              : first.balls;
        const std::string report = std::format(
            "duo: peers={} states={} crates_match={} scores={}:{} balls={} adopted={} refused={} "
            "corrections={} largest_correction={:.2f} state_bytes_per_second={:.0f} round_trip_ms={:.0f} "
            "encrypted={} refused_messages={} online_matches={} kicked={} told={} rules_broken={} "
            "refused_throws={} limited={} dropped_inputs={} honest_score={}",
            peers, first.replication.stats().backend.states_received,
            m_crates_match ? "yes" : "no", m_scores[0], m_scores[1], balls, guests.adopted,
            guests.refused, guests.corrections, guests.largest_correction,
            m_simulated_seconds > 0.0
                ? static_cast<double>(host.backend.state_bytes_sent) / m_simulated_seconds
                : 0.0,
            first.network.stats(first.host).round_trip_ms,
            first.network.encrypted() ? "yes" : "no", refused_messages(), m_online_matches,
            m_anti_cheat.stats().backend.kicks, m_guests[1].kicked.empty() ? "no" : "yes",
            m_rules_broken.size(), host.inputs_rejected, m_host_network.refused(),
            host.inputs_dropped, m_scores[static_cast<std::size_t>(first.seat)]);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
        std::fflush(stdout);
        m_host_replication.stop();
        m_host_network.close();
        for (GuestEnd& guest : m_guests) {
            guest.replication.stop();
            guest.network.close();
        }
    }

private:
    // Messages the encryption dropped, on every end this program has: changed, repeated or sent
    // by a peer that doesn't encrypt.
    [[nodiscard]] std::uint64_t refused_messages() {
        std::uint64_t refused = 0;
        for (runtime::Network* network :
             {&m_host_network, &m_guests[0].network, &m_guests[1].network}) {
            if (runtime::EncryptedTransport* encryption = network->encryption();
                encryption != nullptr) {
                refused += encryption->refused();
            }
        }
        return refused;
    }

    // Whether this program runs the host's world: hosting, or practising alone.
    [[nodiscard]] bool runs_host_world() const {
        return m_role != Role::Guest && m_role != Role::Guests;
    }

    [[nodiscard]] bool serves() const {
        return m_role == Role::Server || m_role == Role::ServerAndGuests;
    }

    void set_up_replication() {
        // The host makes a guest's ball from its throw.
        m_host_replication.add_component<Flight>(
            k_flight_type, runtime::Replication::ComponentCodec<Flight>{.write = &write_flight,
                                                                        .read = &read_flight});
        m_host_replication.on_input = [this](runtime::World& /*world*/, net_transport::PeerId peer,
                                             std::span<const std::byte> bytes) {
            if (bytes.empty()) {
                return;
            }
            const std::optional<ThrowInput> input = read_throw(bytes);
            if (!input.has_value()) {
                refuse_throw(peer, "a throw that can't be read");
                return;
            }
            const auto [eye, forward] = view_of(*m_host.world);
            if (const std::optional<std::string_view> problem =
                    throw_problem(*input, eye, forward)) {
                refuse_throw(peer, *problem);
                return;
            }
            double& banked = m_throws_banked[static_cast<std::size_t>(seat_of(peer))];
            if (banked < 1.0) {
                refuse_throw(peer, "a throw too soon after the last");
                return;
            }
            banked -= 1.0;
            spawn_ball(input->origin, input->direction, seat_of(peer), peer, input->key);
        };
        for (GuestEnd& guest : m_guests) {
            guest.replication.add_component<Flight>(
                k_flight_type, runtime::Replication::ComponentCodec<Flight>{
                                   .write = &write_flight, .read = &read_flight});
            // The guest makes its ball at once, and flies the balls it threw until the host's
            // arrive, and after, from where the host had them.
            guest.replication.on_predict = [this, &guest](runtime::World& world,
                                                          std::span<const std::byte> bytes,
                                                          bool replaying) {
                const std::optional<ThrowInput> input = read_throw(bytes);
                if (input.has_value() && !replaying) {
                    const runtime::Entity ball = make_ball(world);
                    world.registry().get<runtime::Transform>(ball).position =
                        input->origin + input->direction * 1.5f;
                    world.registry().emplace<Flight>(ball,
                                                     Flight{throw_velocity(input->direction)});
                    guest.replication.predict_spawn(world, ball, input->key, k_ball_kind);
                    if (m_role == Role::Guest) {
                        m_audio.play(m_throw_sound, audio::PlayDesc{.volume = 0.7f});
                    }
                }
                fly_own_balls(guest, world, static_cast<float>(m_step_seconds));
            };
            // Balls the guest sees for the first time, thrown by others.
            guest.replication.on_spawn = [this, &guest](runtime::World& world,
                                                        runtime::Entity entity,
                                                        std::uint16_t kind) {
                if (kind == k_ball_kind) {
                    world.registry().emplace_or_replace<runtime::MeshRenderer>(
                        entity, m_ball, Vec4{1.0f, 0.5f, 0.1f, 1.0f});
                    ++guest.balls;
                }
            };
        }
    }

    // A thrown ball's flight, as the physics would fly it, but for what it hits: it bounces off
    // the ground, stops when it has stopped, and the host's own state corrects the rest.
    void fly_own_balls(GuestEnd& guest, runtime::World& world, float step) {
        runtime::Registry& registry = world.registry();
        for (const auto [entity, flight, transform] :
             registry.view<Flight, runtime::Transform>().each()) {
            // A ball that has stopped is resting on something the flight doesn't know of.
            const Vec3 v = flight.velocity;
            if (!guest.replication.controls(world, entity) ||
                v.x * v.x + v.y * v.y + v.z * v.z < 1.0f) {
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
        (void)ui.set_value(m_lobby, "address", m_address);
        // Without online services, as a build whose project lists none, the button isn't there.
        (void)ui.set_class(m_lobby, "online", "offline", !m_online[0].available());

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
        if (m_role == Role::Guest || m_role == Role::Guests) {
            for (GuestEnd& guest : m_guests) {
                if (guest.side.world != nullptr) {
                    return *guest.side.world;
                }
            }
        }
        return *m_host.world;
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
        if (runs_host_world()) {
            m_physics.attach(m_host.world.get());
        }
        m_thrown.clear();
        m_scores = {0, 0};
        DREAM_LOG_INFO("A new round");
        // Guests jump to the new world, rather than see the crates fly back.
        m_host_replication.host_restart();
        send_scores();
        return {};
    }

    // Hosting, as a player (Role::Host) or as a server without one (Role::Server). False, with the
    // reason in the status, when the port couldn't be opened.
    bool start_hosting(Role role) {
        const bool server = role == Role::Server;
        const core::Result<void> hosting = m_host_network.host(net_transport::HostDesc{
            .address = m_bind,
            .port = m_port,
            .max_peers = server ? static_cast<std::uint32_t>(k_seats) : 1,
            .game = k_game});
        if (!hosting.has_value()) {
            set_status(std::format("Couldn't host: {}", hosting.error().message));
            return false;
        }
        m_role = role;
        m_host_replication.start_host(
            static_cast<std::uint16_t>(std::lround(1.0 / m_step_seconds)));
        show_lobby(false);
        set_status(server ? std::format("Serving on port {}: waiting for two players",
                                        m_host_network.port())
                          : std::format("Waiting for a player on port {}", m_host_network.port()));
        return true;
    }

    // Joins the host at `address`, or without one, searches the local network until one answers.
    void start_joining(const std::string& address) {
        m_role = Role::Alone;
        m_joining = address.empty();
        if (!address.empty()) {
            const auto [host, port] = split_address(address, m_port);
            connect_guest(m_guests[0], host, port);
            return;
        }
        set_status("Looking for a match on this network");
        m_search_wait = 0.0f;
    }

    void search_again(float delta) {
        if (!m_joining || m_guests[0].host != 0) {
            return;
        }
        m_search_wait -= delta;
        if (m_search_wait <= 0.0f) {
            m_search_wait = 1.0f;
            if (const core::Result<void> searched = m_guests[0].network.search(
                    net_transport::SearchDesc{.port = m_port, .game = k_game});
                !searched.has_value()) {
                set_status(std::format("Couldn't search: {}", searched.error().message));
                m_joining = false;
            }
        }
    }

    void connect_guest(GuestEnd& guest, const std::string& address, std::uint16_t port) {
        const core::Result<net_transport::PeerId> peer = guest.network.connect(
            net_transport::ConnectDesc{.address = address, .port = port});
        if (!peer.has_value()) {
            set_status(std::format("Couldn't join: {}", peer.error().message));
            return;
        }
        guest.host = peer.value();
        set_status(std::format("Joining {} on port {}", address, port));
    }

    // A server offers itself to matchmaking, which hands it to players while it has none.
    void offer_server() {
        if (!m_server_online.available() || !serves() || m_host_network.port() == 0) {
            return;
        }
        const std::string address = !m_public_address.empty() ? m_public_address
                                     : !m_bind.empty()          ? m_bind
                                                                : std::string("127.0.0.1");
        if (m_server_id.empty()) {
            m_server_id = "duo-" + core::random_id().substr(0, 12);
        }
        m_server_online.offer_server(online_services::Server{.id = m_server_id,
                                                             .address = address,
                                                             .port = m_host_network.port(),
                                                             .server_key = m_host_network.key(),
                                                             .mode = std::string(k_mode)});
        DREAM_LOG_INFO("Offering this server to matchmaking as '{}' at {}:{}", m_server_id, address,
                       m_host_network.port());
    }

    // Each guest this program plays asks for a match.
    void find_online_matches() {
        const std::size_t ends = m_role == Role::ServerAndGuests || m_role == Role::Guests ? 2 : 1;
        for (std::size_t i = 0; i < ends; ++i) {
            m_online[i].find_match(k_mode);
        }
        set_status("Looking for a match online");
    }

    // A player's "Play online".
    void play_online() {
        if (m_guests[0].host != 0) {
            return;
        }
        m_role = Role::Alone;
        m_joining = false;
        m_online[0].find_match(k_mode);
        set_status("Signing in");
    }

    void update_online() {
        m_server_online.update();
        for (const online_services::Event& event : m_server_online.events()) {
            if (event.kind == online_services::EventKind::Failed) {
                DREAM_LOG_WARNING("{}", event.message);
            }
        }
        for (std::size_t i = 0; i < m_online.size(); ++i) {
            m_online[i].update();
            for (const online_services::Event& event : m_online[i].events()) {
                on_online_event(m_guests[i], event);
            }
        }
    }

    void on_online_event(GuestEnd& guest, const online_services::Event& event) {
        using online_services::EventKind;
        switch (event.kind) {
        case EventKind::SignedIn:
            DREAM_LOG_INFO("Signed in as {}", event.player);
            set_status("Looking for a match online");
            break;
        case EventKind::MatchFound: {
            ++m_online_matches;
            DREAM_LOG_INFO("Matchmaking gave the server at {}:{}", event.match.address,
                           event.match.port);
            if (const core::Result<void> pinned = guest.network.set_server_key(event.match.server_key);
                !pinned.has_value()) {
                set_status(std::format("Couldn't join: {}", pinned.error().message));
                break;
            }
            connect_guest(guest, event.match.address, event.match.port);
            break;
        }
        case EventKind::Failed:
            set_status(event.message);
            break;
        case EventKind::Cancelled:
            set_status("Stopped looking for a match");
            break;
        }
    }

    // The seat a guest of the host has: on a server, the first free one; on a player's host, 1.
    int seat_of(net_transport::PeerId peer) const {
        const auto seat = m_seats.find(peer);
        return seat != m_seats.end() ? seat->second : 1;
    }

    void on_host_event(runtime::App& app, const Event& event) {
        switch (event.kind) {
        case Event::Kind::Connected: {
            int seat = 1;
            if (serves()) {
                seat = 0;
                while (std::ranges::any_of(m_seats,
                                           [seat](const auto& taken) { return taken.second == seat; })) {
                    ++seat;
                }
            }
            m_seats[event.peer] = seat;
            m_server_online.set_server_players(static_cast<std::uint32_t>(m_seats.size()));
            DREAM_LOG_INFO("Player {} joined{}", seat + 1,
                           event.address.empty() ? std::string()
                                                 : std::format(" from {}", event.address));
            set_status(m_seats.size() < (serves() ? k_seats : 1)
                           ? "One player here: waiting for another"
                           : "Two players: knock the crates down first");
            send_scores();
            break;
        }
        case Event::Kind::Disconnected:
            DREAM_LOG_INFO("Player {} left", seat_of(event.peer) + 1);
            m_seats.erase(event.peer);
            m_server_online.set_server_players(static_cast<std::uint32_t>(m_seats.size()));
            set_status(serves() ? std::format("{} players here", m_seats.size())
                                : std::string("The other player left"));
            // A server's next players get a fresh round.
            if (serves() && m_seats.empty()) {
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
            }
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

    void on_guest_event(runtime::App& app, GuestEnd& guest, const Event& event) {
        const bool playing_one = m_role != Role::Both && m_role != Role::ServerAndGuests &&
                                 m_role != Role::Guests;
        switch (event.kind) {
        case Event::Kind::Found:
            if (m_joining && guest.host == 0) {
                connect_guest(guest, event.address, event.port);
            }
            break;
        case Event::Kind::Connected:
            m_joining = false;
            guest.kicked.clear();
            if (core::Result<void> loaded = load(app, guest.side); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
                return;
            }
            guest.replication.start_guest(event.peer);
            if (playing_one) {
                m_role = Role::Guest;
                m_physics.attach(nullptr);
                show_lobby(false);
                set_status("Joined: knock the crates down first");
            }
            break;
        case Event::Kind::Disconnected:
            guest.host = 0;
            guest.replication.stop();
            if (m_role == Role::Guest) {
                m_role = Role::Alone;
                guest.side.world.reset();
                // A fresh round of the player's own.
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
                show_lobby(true);
                set_status(guest.kicked.empty() ? std::string("The host left") : guest.kicked);
            } else if (playing_one) {
                set_status(m_joining ? "Looking for a match on this network"
                                     : "No host answered there");
            }
            break;
        case Event::Kind::Received:
            if (event.channel == k_game_channel) {
                on_guest_message(guest, event);
            }
            break;
        }
    }

    void on_guest_message(GuestEnd& guest, const Event& event) {
        Reader reader(event.data);
        switch (reader.get<Message>()) {
        case Message::Kicked: {
            // The host's words, kept to letters a screen can show.
            guest.kicked.clear();
            for (std::size_t i = 1; i < event.data.size() && guest.kicked.size() < k_longest_reason;
                 ++i) {
                const auto letter = static_cast<char>(event.data[i]);
                guest.kicked.push_back(letter >= ' ' && letter <= '~' ? letter : '?');
            }
            DREAM_LOG_WARNING("The host disconnected this player: {}", guest.kicked);
            break;
        }
        case Message::Scores: {
            const auto first = reader.get<std::int32_t>();
            const auto second = reader.get<std::int32_t>();
            const auto seat = reader.get<std::uint8_t>();
            if (reader.ok() && seat < k_seats) {
                guest.seat = seat;
                if (!runs_host_world()) {
                    m_scores = {first, second};
                }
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

    // A throw where the player aimed: the host's own, or a guest's, sent to the host.
    void throw_from(runtime::App& app, float x, float y) {
        const bool guest = m_role == Role::Guest;
        const std::optional<runtime::CameraRay> ray =
            runtime::camera_ray(shown(), app.surface_size(), {x, y});
        if (!ray.has_value()) {
            return;
        }
        if (guest) {
            guest_throw(m_guests[0], ray->origin, ray->direction);
        } else if (m_simulated_seconds >= m_host_next_throw_at) {
            m_host_next_throw_at = m_simulated_seconds + k_throw_seconds;
            spawn_ball(ray->origin, ray->direction, 0, 0, 0);
        }
    }

    // A guest's throw, made on the next fixed step and sent with that step's input; no sooner
    // than k_throw_seconds after its last, as the host allows.
    void guest_throw(GuestEnd& guest, Vec3 origin, Vec3 direction) {
        if (guest.replication.role() != runtime::Replication::Role::Guest ||
            m_simulated_seconds < guest.next_throw_at) {
            return;
        }
        guest.next_throw_at = m_simulated_seconds + k_throw_seconds;
        guest.next_throw = ThrowInput{origin, direction, guest.replication.reserve_spawn_key()};
    }

    void refuse_throw(net_transport::PeerId peer, std::string_view problem) {
        ++m_rules_broken[std::string(problem)];
        m_host_replication.reject_input(peer, problem);
    }

    // A ball in the host's world: `seat` is whose score its hits count for, and `owner` and `key`
    // the guest it came from, and its number for it; 0 for the host's own.
    void spawn_ball(Vec3 origin, Vec3 direction, int seat, net_transport::PeerId owner,
                    std::uint32_t key) {
        runtime::Registry& registry = m_host.world->registry();
        const runtime::Entity ball = make_ball(*m_host.world);
        registry.get<runtime::Transform>(ball).position = origin + direction * 1.5f;
        registry.emplace<Thrown>(ball, Thrown{seat});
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
        if (m_role == Role::Host || m_role == Role::Alone || (m_role == Role::Both && owner == 0)) {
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
            !runs_host_world()) {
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
                ++m_scores[static_cast<std::size_t>(thrown->seat)];
                send_scores();
            }
        }
        if (m_sound_cooldown <= 0.0f) {
            if (!serves()) {
                play_hit(contact.point);
            }
            m_host_network.send_to_all(k_game_channel, Delivery::Unreliable,
                                       Writer().put(Message::Hit).put(contact.point).bytes());
            m_sound_cooldown = 0.06f;
        }
    }

    void play_hit(Vec3 point) {
        // Many contacts can begin in one step; a short pause keeps them from piling up.
        m_audio.play_at(m_hit_sound, point,
                        audio::PlayDesc{.min_distance = 4.0f, .max_distance = 40.0f});
        m_sound_cooldown = 0.06f;
    }

    // Each guest gets both seats' scores and which seat is theirs.
    void send_scores() {
        for (const auto& [peer, seat] : m_seats) {
            (void)m_host_network.send(peer, k_game_channel, Delivery::Reliable,
                                      Writer()
                                          .put(Message::Scores)
                                          .put(m_scores[0])
                                          .put(m_scores[1])
                                          .put(static_cast<std::uint8_t>(seat))
                                          .bytes());
        }
    }

    void show_scores() {
        const std::size_t mine =
            m_role == Role::Guest ? static_cast<std::size_t>(m_guests[0].seat) : 0;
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
            start_hosting(Role::Host);
        } else if (event.element_id == "join") {
            start_joining({});
        } else if (event.element_id == "join_address") {
            const std::string address =
                m_interface.ui().value(m_lobby, "address").value_or(std::string());
            if (address.empty()) {
                set_status("Type the address of a host or a server first");
            } else {
                start_joining(address);
            }
        } else if (event.element_id == "online") {
            play_online();
        } else if (event.element_id == "alone") {
            show_lobby(false);
        } else if (event.element_id == "restart") {
            if (m_role == Role::Guest) {
                if (m_guests[0].host != 0) {
                    (void)m_guests[0].network.send(m_guests[0].host, k_game_channel,
                                                   Delivery::Reliable,
                                                   Writer().put(Message::Restart).bytes());
                }
            } else if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                DREAM_LOG_ERROR("{}", restarted.error().message);
            }
        }
    }

    // Whether every end this check plays has joined, so its throws can start.
    [[nodiscard]] bool all_joined() const {
        const auto joined = [](const GuestEnd& guest) {
            return guest.replication.role() == runtime::Replication::Role::Guest &&
                   guest.replication.stats().backend.states_received > 0;
        };
        switch (m_role) {
        case Role::Both:
            return joined(m_guests[0]);
        case Role::ServerAndGuests:
        case Role::Guests:
            return joined(m_guests[0]) && joined(m_guests[1]);
        default:
            return false;
        }
    }

    // The ends throw at fixed times once all have joined, and the guests' crates are compared
    // once they have settled: with the host's, or for guests alone, with each other's.
    void run_script(runtime::App& app) {
        if (!m_script_started) {
            if (!all_joined()) {
                // A server that never answers ends the check, failing it.
                if (m_simulated_seconds > 20.0) {
                    DREAM_LOG_ERROR("Not every end joined within 20 seconds");
                    m_script_done = true;
                }
                return;
            }
            m_script_started = true;
            m_script_start = m_simulated_seconds;
            m_script_seconds = 0.0;
        }
        const double now = m_simulated_seconds - m_script_start;
        const auto at = [this, now](double seconds) {
            return m_script_seconds < seconds && now >= seconds;
        };
        if (m_cheat) {
            cheat(now, at);
        }
        const platform::SurfaceSize size = app.surface_size();
        const float middle_x = 0.5f * static_cast<float>(size.width);
        const float aim_y = 0.6f * static_cast<float>(size.height);
        // At the middle, from the first guest.
        if (at(0.8) || at(1.6)) {
            if (const std::optional<runtime::CameraRay> ray = runtime::camera_ray(
                    *m_guests[0].side.world, size, {middle_x, aim_y});
                ray.has_value()) {
                guest_throw(m_guests[0], ray->origin, ray->direction);
            }
        }
        if (at(1.2)) {
            // At the left tower, aimed high, since the ball drops on the way: the host's own, or
            // with no player on the host, the second guest's.
            const Vec3 camera{0.0f, 3.5f, 12.0f};
            const Vec3 to = normalized(Vec3{-3.0f, 2.8f, -1.0f} - camera);
            if (m_role == Role::Both) {
                spawn_ball(camera, to, 0, 0, 0);
            } else if (!m_cheat) {
                guest_throw(m_guests[1], camera, to);
            }
        }
        if (at(7.0)) {
            switch (m_role) {
            case Role::Both:
                m_crates_match = crates_match(*m_host.world, m_guests[0]);
                break;
            case Role::ServerAndGuests:
                // A cheater was disconnected: only the honest guest's world is compared.
                m_crates_match = crates_match(*m_host.world, m_guests[0]) &&
                                 (m_cheat || crates_match(*m_host.world, m_guests[1]));
                break;
            default:
                // With a cheater disconnected there is no second world to compare with.
                m_crates_match = m_cheat || crates_match(*m_guests[0].side.world, m_guests[1]);
                break;
            }
            m_script_done = true;
        }
        m_script_seconds = now;
    }

    // The second guest cheats, as a changed program could (ADR 0121): from 0.3 to 1.3 seconds it
    // floods the host with messages and sends five inputs a step; from 1.5 seconds it throws
    // what no player can, one rule after another, until the host disconnects it.
    template <typename At> void cheat(double now, const At& at) {
        GuestEnd& cheater = m_guests[1];
        if (cheater.host == 0) {
            m_speed_hack = false;
            return;
        }
        m_speed_hack = now >= 0.3 && now < 1.3;
        if (m_speed_hack) {
            const std::vector<std::byte> junk(40, std::byte{0xee});
            for (int i = 0; i < 20; ++i) {
                (void)cheater.network.send(cheater.host, k_game_channel,
                                           net_transport::Delivery::Unreliable, junk);
            }
        }
        const auto [eye, forward] = view_of(*cheater.side.world);
        for (int i = 0; i < 15; ++i) {
            if (!at(1.5 + 0.1 * i)) {
                continue;
            }
            const std::uint32_t key = cheater.replication.reserve_spawn_key();
            switch (i % 5) {
            case 0: // From beside the crates.
                cheater.next_throw = ThrowInput{Vec3{0.0f, 2.0f, -1.0f}, forward, key};
                break;
            case 1: // Fifty times as fast.
                cheater.next_throw = ThrowInput{eye, forward * 50.0f, key};
                break;
            case 2: // Numbers that aren't.
                cheater.next_throw = ThrowInput{eye, Vec3{std::nanf(""), 0.0f, -1.0f}, key};
                break;
            case 3: // Backwards.
                cheater.next_throw = ThrowInput{eye, forward * -1.0f, key};
                break;
            default: // Three good throws in a row.
                m_fast_throws = 3;
                break;
            }
        }
    }

    // Each fixed step: the cheater's extra inputs and its throws in a row.
    void cheat_on_step() {
        GuestEnd& cheater = m_guests[1];
        if (!m_cheat || cheater.side.world == nullptr ||
            cheater.replication.role() != runtime::Replication::Role::Guest) {
            return;
        }
        if (m_fast_throws > 0 && !cheater.next_throw.has_value()) {
            --m_fast_throws;
            const auto [eye, forward] = view_of(*cheater.side.world);
            cheater.next_throw =
                ThrowInput{eye, forward, cheater.replication.reserve_spawn_key()};
        }
        if (m_speed_hack) {
            for (int i = 0; i < 4; ++i) {
                cheater.replication.guest_step(*cheater.side.world, {});
            }
        }
    }

    // Whether `guest` sees every crate where `world` has it.
    static bool crates_match(runtime::World& world, GuestEnd& guest) {
        if (guest.side.world == nullptr) {
            return false;
        }
        int crates = 0;
        for (const auto [entity, target, transform] :
             world.registry().view<Target, runtime::Transform>().each()) {
            const runtime::Replicated* const replicated =
                world.registry().try_get<runtime::Replicated>(entity);
            if (replicated == nullptr) {
                continue;
            }
            ++crates;
            const std::uint32_t id = replicated->id;
            const runtime::Entity other = guest.replication.find(id);
            if (!guest.side.world->registry().valid(other)) {
                DREAM_LOG_ERROR("The guest has no crate {}", id);
                return false;
            }
            const Vec3 a = transform.position;
            const Vec3 b = guest.side.world->registry().get<runtime::Transform>(other).position;
            const Vec3 apart = a - b;
            if (apart.x * apart.x + apart.y * apart.y + apart.z * apart.z > 0.05f * 0.05f) {
                DREAM_LOG_ERROR("Crate {} is at ({}, {}, {}) on one end, but ({}, {}, {}) on the "
                                "other",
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
    // The host's end, and two guests' ends: a program plays both guests only in checks.
    runtime::Network m_host_network;
    runtime::Replication m_host_replication;
    std::array<GuestEnd, k_seats> m_guests;
    // After the network and replication it watches, so it stops first.
    runtime::AntiCheat m_anti_cheat;
    // The server's online services, and each guest's: a program plays both guests only in checks.
    runtime::OnlineServices m_server_online;
    std::array<runtime::OnlineServices, k_seats> m_online;

    Side m_host;
    runtime::AssetRef<runtime::ModelAsset> m_ball;
    runtime::AssetRef<runtime::SoundAsset> m_throw_sound;
    runtime::AssetRef<runtime::SoundAsset> m_hit_sound;
    runtime::AssetRef<runtime::SoundAsset> m_click_sound;
    runtime::Subscription m_contacts;
    runtime::Subscription m_ui_events;
    ui::DocumentHandle m_hud;
    ui::DocumentHandle m_lobby;
    std::deque<runtime::Entity> m_thrown;
    // The host's guests, and their seats.
    std::map<net_transport::PeerId, int> m_seats;

    std::string m_address;
    std::string m_bind;
    std::string m_public_address;
    std::string m_server_id;
    std::uint16_t m_port = k_default_port;
    Role m_role = Role::Alone;
    std::array<std::int32_t, k_seats> m_scores{0, 0};
    std::array<std::int32_t, k_seats> m_shown_scores{-1, -1};
    double m_step_seconds = 1.0 / 60.0;
    double m_simulated_seconds = 0.0;
    double m_script_start = 0.0;
    double m_script_seconds = 0.0;
    std::int64_t m_frames = 0;
    float m_search_wait = 0.0f;
    float m_sound_cooldown = 0.0f;
    bool m_joining = false;
    bool m_lobby_shown = false;
    bool m_scripted = false;
    bool m_online_play = false;
    int m_online_matches = 0;
    bool m_script_started = false;
    bool m_script_done = false;
    bool m_crates_match = false;
    // Throws each seat may still make at once, refilled with time; and the host player's next.
    std::array<double, k_seats> m_throws_banked{k_throws_banked, k_throws_banked};
    double m_host_next_throw_at = 0.0;
    // Guests' throws the host refused, by why.
    std::map<std::string, int> m_rules_broken;
    // For the cheat check.
    bool m_cheat = false;
    bool m_speed_hack = false;
    int m_fast_throws = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ArcadeDuo>();
}
