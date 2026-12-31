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
//
// "Your player", in the standings, keeps the player (ADR 0152): a recovery code to write down, or a
// store account linked to them, either of which gets them back on another device; and deletes them.
// The check "accounts" goes through all of it, with a made-up account, and plays no match.
//
// Through the relay (ADR 0123), for players who can't reach each other: "Host online" opens a
// room on the game's relay, [network.relay], and shows its code, which the other player types and
// joins. A lobby with no free server starts on its owner's room. Online services sign each player's
// ticket for the relay. [duo] relay = true has the check "both" play that way, and run_relay = true
// runs a relay in the program too. Where both players' routers let them, they then play directly
// (ADR 0134), which the report's direct says.
//
// Ranked (ADR 0132): "Play ranked" asks for a match of k_ranked_mode, which servers started with
// [duo] mode = "duo_ranked" play, and which the online services rank when their settings list it.
// A ranked match ends after [duo] match_seconds, or once every crate is down, and its server
// reports both players' scores by their accounts; the players see each one's rating before and
// after, and may ask for a rematch, which starts on the same server once both have. A player who
// leaves a running match loses it. "Standings" shows the player's recent ranked matches and the
// leaderboard. [duo] ranked = true has the checks' guests play two ranked matches that way.
//
// Hidden information (ADR 0135): [duo] secrets = true gives each seat a mark over one of the
// crates, which the host sends only to that seat's player, as a game with fog of war or cards in
// hand would. The report says whether each guest saw its own, and how many of the others' came.

#include "dream/core/json_text.h"
#include "dream/core/log.h"
#include "dream/runtime/anti_cheat.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/game.h"
#include "dream/runtime/network.h"
#include "dream/runtime/online_services.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/player_account.h"
#include "dream/runtime/relay.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <chrono>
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
// Ranked matches' mode (ADR 0132): the online services decide whether they rank it.
constexpr std::string_view k_ranked_mode = "duo_ranked";
// How long a ranked match lasts, unless [duo] match_seconds says otherwise.
constexpr double k_match_seconds = 90.0;
// How many of a player's matches, and of the leaderboard, the standings show.
constexpr std::uint32_t k_standings_shown = 10;
// What the online services keep for each player (ADR 0150): the coins the server gives for ranked
// matches, and the leaderboard the player last looked at, which their own game saves.
constexpr std::string_view k_coins = "coins";
constexpr std::string_view k_board = "board";
// Tells these requests' answers from the others'; no peer has this id.
constexpr std::uint32_t k_data_ticket = 0xFFFFFFFF;
// The game's own messages; replication has its channel.
constexpr std::uint8_t k_game_channel = 0;
static_assert(k_game_channel != runtime::Replication::k_channel);
constexpr std::size_t k_most_balls = 20;
constexpr std::uint16_t k_ball_kind = 1;
// A seat's secret mark is this kind plus the seat.
constexpr std::uint16_t k_secret_kind = 2;
constexpr std::uint16_t k_flight_type = runtime::Replication::k_first_game_type;
constexpr float k_ball_radius = 0.3f;
// The floor reaches this far from the middle, along x and z, as range.toml has it.
constexpr float k_floor_reach = 10.0f;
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

// Hello: a guest's session token, which a server with online services checks (ADR 0122).
// MatchStart, MatchOver and Results: a ranked match's length, its final scores, and each player's
// rating before and after (ADR 0132). Rematch: a guest asks for one, and the server tells the
// players who asked.
enum class Message : std::uint8_t {
    Scores = 1,
    Restart,
    Hit,
    Kicked,
    Hello,
    MatchStart,
    MatchOver,
    Results,
    Rematch,
};

// What a proof of the player's store account was asked for (ADR 0152).
enum class ProofFor { Link, SignIn };

// What the server waits for from its online services, about a ranked match.
enum class ServicesAsked : std::uint8_t { None, Report, Rematch };

// What this program is: practising alone, a host that plays too, a guest, or a server without a
// player of its own; and for checks, several of those in one program.
enum class Role : std::uint8_t { Alone, Host, Guest, Server, Both, ServerAndGuests, Guests };

// What a player does through the relay once online services give a ticket for it: hosts a room,
// joins one by its code, or hosts the room a lobby starts on.
enum class RelayPlan : std::uint8_t { None, Host, Join, LobbyHost };

struct RelayWait {
    RelayPlan plan = RelayPlan::None;
    std::string code;
    bool after_sign_in = false;
};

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

// "host", "host:port", "[v6 address]" or "[v6 address]:port": the host, without brackets, and the
// port given or `port`.
std::pair<std::string, std::uint16_t> split_address(std::string_view text, std::uint16_t port) {
    std::string_view host = text;
    std::string_view number;
    if (const std::size_t bracket = text.find(']');
        text.starts_with('[') && bracket != std::string_view::npos) {
        host = text.substr(1, bracket - 1);
        number = text.substr(bracket + 1);
        if (!number.empty() && number.front() != ':') {
            return {std::string(text), port};
        }
    } else if (const std::size_t colon = text.find(':');
               colon != std::string_view::npos && colon == text.rfind(':')) {
        host = text.substr(0, colon);
        number = text.substr(colon);
    }
    if (number.empty()) {
        return {std::string(host), port};
    }
    number.remove_prefix(1);
    std::uint16_t given = 0;
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), given);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || given == 0) {
        return {std::string(text), port};
    }
    return {std::string(host), given};
}

// A short text in a message: its length, then its letters, at most 255.
void put_text(Writer& writer, std::string_view text) {
    const std::string_view told = text.substr(0, 255);
    writer.put(static_cast<std::uint8_t>(told.size()));
    const auto* bytes = reinterpret_cast<const std::byte*>(told.data());
    writer.buffer().insert(writer.buffer().end(), bytes, bytes + told.size());
}

// A text put_text wrote, kept to letters a screen can show.
std::string read_text(Reader& reader) {
    const auto size = reader.get<std::uint8_t>();
    std::string text;
    for (std::uint8_t i = 0; i < size && reader.ok(); ++i) {
        const auto letter = static_cast<char>(reader.get<std::uint8_t>());
        text.push_back(letter >= ' ' && letter <= '~' ? letter : '?');
    }
    return text;
}

// "You won 3 to 2", from the scores and the player's seat.
std::string outcome(const std::array<std::int32_t, 2>& scores, int seat) {
    const std::int32_t mine = scores[static_cast<std::size_t>(seat)];
    const std::int32_t theirs = scores[static_cast<std::size_t>(1 - seat)];
    return std::format("{} {} to {}",
                       mine > theirs   ? "You won"
                       : mine < theirs ? "You lost"
                                       : "A draw,",
                       mine, theirs);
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
    // The seats whose secret marks the host sent it.
    std::set<int> secrets;
    // Whether it told the host who it is.
    bool said_hello = false;
    // Its ranked match (ADR 0132): when it ends, in the program's simulated seconds, 0 for none;
    // whether it has, and with what scores; and how many matches started and results came.
    double match_ends_at = 0.0;
    bool match_over = false;
    std::array<std::int32_t, k_seats> final_scores{0, 0};
    int matches_started = 0;
    int results_seen = 0;
    int rematches_asked = 0;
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
        m_lobby_play = config.get_bool("duo.lobby").value_or(false);
        m_relay_check = config.get_bool("duo.relay").value_or(false);
        // Where to host through the relay, when the services hand out relays by region.
        m_relay_region = std::string(config.get_string("duo.relay_region").value_or(""));
        m_interrupt = std::string(config.get_string("duo.interrupt").value_or(""));
        m_interrupt_seconds = config.get_float("duo.interrupt_seconds").value_or(3.0);
        // The guests play another version, as an old build of the game would (ADR 0129).
        m_guest_version = std::string(config.get_string("duo.guest_version").value_or(""));
        // A server's mode, as matchmaking names its matches, and a ranked match's length.
        m_mode = std::string(config.get_string("duo.mode").value_or(k_mode));
        m_match_seconds = config.get_float("duo.match_seconds").value_or(k_match_seconds);
        // The checks' guests play ranked matches.
        m_ranked_play = config.get_bool("duo.ranked").value_or(false);
        m_secrets = config.get_bool("duo.secrets").value_or(false);
        if (m_mode.empty() || m_match_seconds <= 0.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "[duo] mode must have a name, and match_seconds be more than 0"};
        }
        if (!m_interrupt.empty() && m_interrupt != "guest" && m_interrupt != "host") {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "[duo] interrupt must be \"guest\" or \"host\""};
        }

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
        if (config.get_bool("duo.run_relay").value_or(false)) {
            if (core::Result<void> started = start_relay(app); !started.has_value()) {
                return started;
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
        // A kicked player's account is banned too, where [anti_cheat] ban_minutes says (ADR 0122).
        m_anti_cheat.use_bans(m_server_online);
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
        if (!m_guest_version.empty()) {
            for (std::size_t i = 0; i < m_guests.size(); ++i) {
                m_guests[i].network.set_version(m_guest_version);
                m_online[i].set_version(m_guest_version);
            }
        }
        for (core::Result<void> ready :
             {m_server_online.initialize(app, "online_device_server.txt"),
              m_online[0].initialize(app, "online_device.txt"),
              m_online[1].initialize(app, "online_device_2.txt"), m_account.initialize(app)}) {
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
        } else if (role == "both" && (m_relay_check || m_lobby_play)) {
            // Through the relay: the host opens a room and the guest joins it by its code, or both
            // meet in a lobby with no free server, which starts on the owner's room.
            m_role = Role::Both;
            if (m_lobby_play) {
                start_lobby_script();
            } else {
                begin_relay(0, RelayPlan::Host);
            }
        } else if (role == "both") {
            if (!start_hosting(Role::Host)) {
                return {};
            }
            m_role = Role::Both;
            if (!m_guest_version.empty()) {
                // An old version signing in is told to update, where the services say how old.
                m_online[0].sign_in();
            }
            connect_guest(m_guests[0], local, m_host_network.port());
        } else if (role == "server_and_guests") {
            if (!start_hosting(Role::Server)) {
                return {};
            }
            m_role = Role::ServerAndGuests;
            if (m_lobby_play) {
                offer_server();
                start_lobby_script();
            } else if (m_online_play) {
                offer_server();
                find_online_matches();
            } else {
                for (std::size_t i = 0; i < m_guests.size(); ++i) {
                    m_online[i].sign_in();
                    connect_guest(m_guests[i], local, m_host_network.port());
                }
            }
        } else if (role == "guests") {
            m_role = Role::Guests;
            m_physics.attach(nullptr);
            if (m_lobby_play) {
                start_lobby_script();
            } else if (m_online_play) {
                find_online_matches();
            } else {
                const auto [address, port] =
                    split_address(m_address.empty() ? "127.0.0.1" : m_address, m_port);
                for (GuestEnd& guest : m_guests) {
                    connect_guest(guest, address, port);
                }
            }
        } else if (role == "accounts") {
            m_accounts_check = true;
            m_online[0].sign_in();
        } else if (!role.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("[duo] role must be host, join, server, both, "
                                           "server_and_guests, guests or accounts, not '{}'",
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
            if (m_secrets) {
                // Each guest is on its seat's team, for the secret marks.
                for (const net_transport::PeerId peer : m_host_network.peers()) {
                    m_host_replication.set_team(peer,
                                                static_cast<std::uint32_t>(seat_of(peer) + 1));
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

        if (m_relay_server.has_value()) {
            m_relay_network.update();
            m_relay_server->update();
        }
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
        watch_drops();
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
        watch_relay();
        watch_match(app);
        show_clock();

        if (m_accounts_check) {
            if (m_simulated_seconds > 30.0) {
                DREAM_LOG_ERROR("The accounts check stopped after {} steps", m_accounts_steps);
                m_script_done = true;
            }
        } else if (m_scripted) {
            run_script(app);
        } else if (app.input().was_pressed("throw") && !m_interface.wants_pointer() &&
                   !m_lobby_shown && !m_friends_shown && !m_standings_shown && !m_results_shown &&
                   !m_account_shown && m_role != Role::Server) {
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
            "corrections={} largest_correction={:.2f} state_bytes_per_second={:.0f} "
            "round_trip_ms={:.0f} "
            "encrypted={} refused_messages={} online_matches={} kicked={} told={} rules_broken={} "
            "refused_throws={} limited={} dropped_inputs={} honest_score={} verified={} "
            "lobby_matches={} friends={} chat={} banned={} relayed={} returns={} waited={} "
            "states_after_return={} relay_room={} direct={} ranked_results={} rematches={} "
            "history={} "
            "leaderboard={} around_me={} realtime={} lobby_seconds={:.1f} update_required={} "
            "version_problem={} secrets_mine={} secrets_theirs={} hidden={} coins={} data_kept={} "
            "accounts={}",
            peers, first.replication.stats().backend.states_received, m_crates_match ? "yes" : "no",
            m_scores[0], m_scores[1], balls, guests.adopted, guests.refused, guests.corrections,
            guests.largest_correction,
            m_simulated_seconds > 0.0
                ? static_cast<double>(host.backend.state_bytes_sent) / m_simulated_seconds
                : 0.0,
            first.network.stats(first.host).round_trip_ms, first.network.encrypted() ? "yes" : "no",
            refused_messages(), m_online_matches, m_anti_cheat.stats().backend.kicks,
            m_guests[1].kicked.empty() ? "no" : "yes", m_rules_broken.size(), host.inputs_rejected,
            m_host_network.refused(), host.inputs_dropped,
            m_scores[static_cast<std::size_t>(first.seat)], m_verified, m_lobby_matches,
            m_friends_made ? "yes" : "no", m_chat_heard ? "yes" : "no",
            m_ban_refused ? "yes" : "no", relayed(first) ? "yes" : "no", returns(),
            m_saw_wait ? "yes" : "no",
            m_states_at_return > 0
                ? first.replication.stats().backend.states_received - m_states_at_return
                : 0,
            m_relay_room_told.empty() ? "no" : m_relay_room_told, direct(first) ? "yes" : "no",
            m_ranked_results, std::max(0, first.matches_started - 1), std::max(0, m_history_count),
            m_board_count, m_around_me ? "yes" : "no", m_lobby_realtime ? "yes" : "no",
            m_lobby_seconds, m_update_required.empty() ? "no" : m_update_required,
            m_version_problem.empty() ? "no" : m_version_problem, secrets_mine() ? "yes" : "no",
            secrets_theirs(), host.hidden, m_coins_shown, m_data_kept ? "yes" : "no",
            m_accounts_steps);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
        std::fflush(stdout);
        m_host_replication.stop();
        m_host_network.close();
        for (GuestEnd& guest : m_guests) {
            guest.replication.stop();
            guest.network.close();
        }
        m_relay_server.reset();
        m_relay_network.close();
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

    // The guests this program plays: whether each was sent its own seat's secret mark, and how
    // many marks of other seats they were sent, which must be none.
    [[nodiscard]] std::vector<const GuestEnd*> playing_guests() const {
        std::vector<const GuestEnd*> playing;
        for (const GuestEnd& guest : m_guests) {
            if (guest.side.world != nullptr && guest.host != 0) {
                playing.push_back(&guest);
            }
        }
        return playing;
    }

    [[nodiscard]] bool secrets_mine() const {
        const std::vector<const GuestEnd*> playing = playing_guests();
        return m_secrets && !playing.empty() &&
               std::ranges::all_of(playing, [](const GuestEnd* guest) {
                   return guest->secrets.contains(guest->seat);
               });
    }

    [[nodiscard]] std::size_t secrets_theirs() const {
        std::size_t theirs = 0;
        for (const GuestEnd* guest : playing_guests()) {
            theirs += guest->secrets.size() - (guest->secrets.contains(guest->seat) ? 1 : 0);
        }
        return theirs;
    }

    // The host's secret marks, one for each seat over a crate of its own, sent only to the
    // players of that seat's team (ADR 0135).
    void make_secrets(runtime::World& world) {
        runtime::Registry& registry = world.registry();
        std::vector<std::pair<std::uint32_t, Vec3>> crates;
        for (const auto [entity, target, replicated, transform] :
             registry.view<Target, runtime::Replicated, runtime::Transform>().each()) {
            crates.emplace_back(replicated.id, transform.position);
        }
        if (crates.empty()) {
            return;
        }
        std::ranges::sort(crates, {}, &std::pair<std::uint32_t, Vec3>::first);
        for (std::size_t seat = 0; seat < k_seats; ++seat) {
            const Vec3 over = (seat == 0 ? crates.front() : crates.back()).second;
            const runtime::Entity mark = world.create_entity(std::format("secret_{}", seat));
            runtime::Transform& transform = registry.get<runtime::Transform>(mark);
            transform.position = over + Vec3{0.0f, 1.5f, 0.0f};
            transform.scale = Vec3{0.2f, 0.2f, 0.2f};
            registry.emplace<runtime::Replicated>(
                mark,
                runtime::Replicated{.kind = static_cast<std::uint16_t>(k_secret_kind + seat)});
            registry.emplace<runtime::Relevance>(
                mark, runtime::Relevance{.rule = runtime::Relevance::Rule::Team,
                                         .team = static_cast<std::uint32_t>(seat + 1)});
            // A host that plays sees its own seat's, 0, and not the other's.
            if (seat == 0 && (m_role == Role::Host || m_role == Role::Both)) {
                registry.emplace<runtime::MeshRenderer>(mark, m_ball, Vec4{0.2f, 1.0f, 0.4f, 1.0f});
            }
        }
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
            // After a ranked match ends, throws wait for the rematch.
            if (bytes.empty() || (ranked_server() && m_match_over)) {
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
                } else if (kind >= k_secret_kind && kind < k_secret_kind + k_seats) {
                    world.registry().emplace_or_replace<runtime::MeshRenderer>(
                        entity, m_ball, Vec4{0.2f, 1.0f, 0.4f, 1.0f});
                    guest.secrets.insert(kind - k_secret_kind);
                }
            };
        }
    }

    // A thrown ball's flight, as the physics would fly it, but for what it hits: it bounces off
    // the floor, falls past its edge, stops when it has stopped, and the host's own state corrects
    // the rest.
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
            const float height_before = transform.position.y;
            transform.position = transform.position + flight.velocity * step;
            // Only one that comes down on the floor: a ball already below it is falling beside it.
            if (transform.position.y < k_ball_radius && height_before > 0.0f &&
                std::abs(transform.position.x) <= k_floor_reach &&
                std::abs(transform.position.z) <= k_floor_reach) {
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
        core::Result<ui::DocumentHandle> friends = ui.load_document("assets:/ui/duo_friends.rml");
        if (!friends.has_value()) {
            return friends.error();
        }
        core::Result<ui::DocumentHandle> standings =
            ui.load_document("assets:/ui/duo_standings.rml");
        if (!standings.has_value()) {
            return standings.error();
        }
        core::Result<ui::DocumentHandle> account = ui.load_document("assets:/ui/duo_account.rml");
        if (!account.has_value()) {
            return account.error();
        }
        core::Result<ui::DocumentHandle> results = ui.load_document("assets:/ui/duo_results.rml");
        if (!results.has_value()) {
            return results.error();
        }
        m_hud = hud.value();
        m_lobby = lobby.value();
        m_friends = friends.value();
        m_standings = standings.value();
        m_account_panel = account.value();
        m_results = results.value();
        ui.show(m_hud);
        show_lobby(!m_scripted);
        (void)ui.set_value(m_lobby, "address", m_address);
        // Without online services, as a build whose project lists none, the button isn't there.
        (void)ui.set_class(m_lobby, "online", "offline", !m_online[0].available());
        // Ranked play needs online services that have it (ADR 0132).
        (void)ui.set_class(m_lobby, "ranked_row", "offline", !m_online[0].ranked());
        // Getting a player back needs online services that can, and a store account to link one.
        (void)ui.set_class(m_standings, "account", "offline", !m_online[0].accounts());
        for (const char* button : {"account_link", "account_switch"}) {
            (void)ui.set_class(m_account_panel, button, "offline", !m_account.available());
        }
        // Friends and lobbies need online services that have them.
        (void)ui.set_class(m_lobby, "friends", "offline", !m_online[0].social());
        (void)ui.set_class(m_lobby, "host_online", "offline",
                           !m_online[0].social() || !m_host_network.has_relay());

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
        if (shown || m_friends_shown) {
            show_friends(false);
        }
        if (shown || m_standings_shown) {
            show_standings(false);
        }
        if (shown || m_account_shown) {
            show_account(false);
        }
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
        if (m_secrets) {
            make_secrets(*m_host.world);
        }
        DREAM_LOG_INFO("A new round");
        // Guests jump to the new world, rather than see the crates fly back.
        m_host_replication.host_restart();
        send_scores();
        return {};
    }

    // Hosting, as a player (Role::Host) or as a server without one (Role::Server). False, with the
    // reason in the status, when the port couldn't be opened.
    bool start_hosting(Role role, bool relay = false) {
        // A search under way would find this very host, and join it.
        m_joining = false;
        const bool server = role == Role::Server;
        const core::Result<void> hosting = m_host_network.host(net_transport::HostDesc{
            .address = relay ? std::string("relay") : m_bind,
            .port = m_port,
            .max_peers = server ? static_cast<std::uint32_t>(k_seats) : 1,
            .game = k_game});
        if (!hosting.has_value()) {
            set_status(std::format("Couldn't host: {}", hosting.error().message));
            return false;
        }
        m_role = role;
        m_relay_hosting = relay;
        m_relay_room_told.clear();
        m_relay_problem_told.clear();
        m_host_replication.start_host(
            static_cast<std::uint16_t>(std::lround(1.0 / m_step_seconds)));
        show_lobby(false);
        set_status(relay    ? std::string("Opening a room on the relay")
                   : server ? std::format("Serving on port {}: waiting for two players",
                                          m_host_network.port())
                            : std::format("Waiting for a player on port {}", m_host_network.port()));
        return true;
    }

    // The relay (ADR 0123) ---------------------------------------------------------------------

    // For checks: a relay in this program on 127.0.0.1, at a port the system chooses so checks
    // running at once never meet, or duo.relay_port, which this program's ends then use. It lets in
    // tickets signed with [online_services.local] relay_secret, and its codes start with
    // duo.relay_code_prefix (ADR 0130).
    core::Result<void> start_relay(runtime::App& app) {
        core::Result<std::unique_ptr<net_transport::TransportBackend>> backend =
            app.create_module<net_transport::TransportBackend>();
        if (!backend.has_value()) {
            return backend.error();
        }
        // Its own settings: none of the game's simulated network or encryption.
        if (core::Result<void> started =
                m_relay_network.initialize(
                    core::Config::parse("[network.reconnect]\nenabled = false\n").value(),
                    std::move(backend).value());
            !started.has_value()) {
            return started;
        }
        if (core::Result<void> hosted =
                m_relay_network.host({.address = "127.0.0.1",
                                      .port = static_cast<std::uint16_t>(
                                          app.config().get_int("duo.relay_port").value_or(0)),
                                      .max_peers = 8,
                                      .channels = runtime::relay::k_most_channels + 1,
                                      .game = "relay"});
            !hosted.has_value()) {
            return hosted;
        }
        for (runtime::Network* network :
             {&m_host_network, &m_guests[0].network, &m_guests[1].network}) {
            if (network->relay() != nullptr) {
                runtime::RelaySettings settings = network->relay()->settings();
                settings.address = "127.0.0.1";
                settings.port = m_relay_network.port();
                network->relay()->set_settings(std::move(settings));
            }
        }
        m_relay_server.emplace(
            m_relay_network,
            runtime::RelayServerSettings{
                .secret = std::string(
                    app.config().get_string("online_services.local.relay_secret").value_or("")),
                .code_prefix =
                    std::string(app.config().get_string("duo.relay_code_prefix").value_or(""))});
        return {};
    }

    // The guest end that player `i`'s online services join with: in the check "both", the one
    // guest end, whichever player it is.
    GuestEnd& joiner(std::size_t i) {
        return m_role == Role::Both ? m_guests[0] : m_guests[i];
    }

    [[nodiscard]] bool relayed(GuestEnd& guest) {
        return guest.host != 0 && guest.network.relayed(guest.host);
    }

    // Whether it came through the relay and then connected directly to the host (ADR 0134).
    [[nodiscard]] bool direct(GuestEnd& guest) {
        return guest.host != 0 && guest.network.direct(guest.host);
    }

    // Players who dropped (ADR 0128): the match goes on for the others, with a countdown, and
    // the dropped player's end connects again by itself.
    void watch_drops() {
        for (const runtime::Network::Change& change : m_host_network.changes()) {
            m_saw_wait = m_saw_wait || change.kind == runtime::Network::Change::Kind::Waiting;
            if (change.kind == runtime::Network::Change::Kind::Back) {
                set_status(std::format("Player {} is back", seat_of(change.peer) + 1));
            }
        }
        for (GuestEnd& guest : m_guests) {
            for (const runtime::Network::Change& change : guest.network.changes()) {
                m_saw_wait = m_saw_wait || change.kind == runtime::Network::Change::Kind::Waiting;
                if (change.kind == runtime::Network::Change::Kind::Back && &guest == &m_guests[0]) {
                    m_states_at_return = guest.replication.stats().backend.states_received;
                    if (m_role == Role::Guest) {
                        set_status("Connected again");
                    }
                }
            }
        }
        // A countdown while someone is away, once a second.
        int left = -1;
        std::string who;
        for (const net_transport::PeerId peer : m_host_network.peers()) {
            if (m_host_network.waiting(peer)) {
                left = static_cast<int>(std::ceil(m_host_network.seconds_left(peer)));
                who = std::format("Player {} dropped", seat_of(peer) + 1);
            }
        }
        if (m_role == Role::Guest && m_guests[0].host != 0 &&
            m_guests[0].network.waiting(m_guests[0].host)) {
            left = static_cast<int>(std::ceil(m_guests[0].network.seconds_left(m_guests[0].host)));
            who = "Connection lost: connecting again";
        }
        if (left >= 0 && left != m_countdown_shown) {
            set_status(std::format("{}: waiting up to {} s", who, left));
        }
        m_countdown_shown = left;
    }

    // Times a peer came back to any end of this program.
    [[nodiscard]] std::uint64_t returns() {
        std::uint64_t total = 0;
        for (runtime::Network* network : {&m_host_network, &m_guests[0].network, &m_guests[1].network}) {
            if (network->reconnecting() != nullptr) {
                total += network->reconnecting()->returns();
            }
        }
        return total;
    }

    // Asks player `i`'s online services for a ticket to the relay, signing in first, and then
    // hosts a room, joins room `code`, or hosts the lobby's room.
    void begin_relay(std::size_t i, RelayPlan plan, std::string code = {}) {
        runtime::Network& network = plan == RelayPlan::Join ? joiner(i).network : m_host_network;
        if (!network.has_relay()) {
            set_status("This game has no relay");
            return;
        }
        if (!m_online[i].social()) {
            set_status("Playing through the relay needs the game's online services");
            return;
        }
        m_relay_wait[i] = RelayWait{.plan = plan, .code = std::move(code)};
        if (m_online[i].player().empty()) {
            m_relay_wait[i].after_sign_in = true;
            m_online[i].sign_in();
            set_status("Signing in");
        } else {
            request_relay_ticket(i);
        }
    }

    // A ticket for the relay in this game's region to host, or for the one with the room to join
    // it (ADR 0130).
    void request_relay_ticket(std::size_t i) {
        const RelayWait& wait = m_relay_wait[i];
        m_online[i].request_relay_ticket(
            wait.plan == RelayPlan::Join ? std::string_view{} : m_relay_region, wait.code);
    }

    void on_relay_ticket(std::size_t i, const online_services::Event& event) {
        const std::string& ticket = event.token;
        const RelayWait wait = std::exchange(m_relay_wait[i], RelayWait{});
        runtime::Network& network =
            wait.plan == RelayPlan::Join ? joiner(i).network : m_host_network;
        if (!event.match.address.empty()) {
            DREAM_LOG_INFO("The online services handed out the relay at {}:{}, in {}",
                           event.match.address, event.match.port,
                           event.text.empty() ? std::string("no region") : event.text);
            network.use_relay(event.match.address, event.match.port);
        }
        switch (wait.plan) {
        case RelayPlan::Host:
        case RelayPlan::LobbyHost: {
            m_host_network.set_relay_ticket(ticket);
            const Role before = m_role;
            if (start_hosting(Role::Host, true) && before == Role::Both) {
                m_role = Role::Both;
            }
            m_relay_lobby = wait.plan == RelayPlan::LobbyHost;
            break;
        }
        case RelayPlan::Join: {
            GuestEnd& guest = joiner(i);
            guest.network.set_relay_ticket(ticket);
            connect_guest(guest, "relay:" + wait.code, 0);
            break;
        }
        case RelayPlan::None:
            break;
        }
    }

    // Each frame: the room's code once the relay gives it, for the other player or the lobby, and
    // why the relay refused or lost this host.
    void watch_relay() {
        if (!m_relay_hosting) {
            return;
        }
        const std::string room = m_host_network.relay_room();
        if (!room.empty() && room != m_relay_room_told) {
            m_relay_room_told = room;
            if (m_relay_lobby) {
                m_relay_lobby = false;
                m_online[0].start_lobby_on_relay(room, m_host_network.key());
                set_status("Starting the lobby's match through the relay");
            } else {
                set_status(std::format("Hosting online in room {}: the other player types {} and "
                                       "presses Join",
                                       room, room));
                if (m_scripted && m_role == Role::Both) {
                    begin_relay(1, RelayPlan::Join, room);
                }
            }
        }
        const std::string problem = m_host_network.relay_problem();
        if (!problem.empty() && problem != m_relay_problem_told) {
            m_relay_problem_told = problem;
            set_status(problem);
        }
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
                                                             .mode = m_mode});
        DREAM_LOG_INFO("Offering this server to matchmaking as '{}' at {}:{}", m_server_id, address,
                       m_host_network.port());
    }

    // Each guest this program plays asks for a match.
    void find_online_matches() {
        const std::size_t ends = m_role == Role::ServerAndGuests || m_role == Role::Guests ? 2 : 1;
        for (std::size_t i = 0; i < ends; ++i) {
            m_online[i].find_match(m_ranked_play ? k_ranked_mode : k_mode);
        }
        set_status("Looking for a match online");
    }

    // A player's "Play online", or "Play ranked".
    void play_online(std::string_view mode) {
        if (m_guests[0].host != 0) {
            return;
        }
        show_lobby(true);
        m_role = Role::Alone;
        m_joining = false;
        m_online[0].find_match(mode);
        set_status(mode == k_ranked_mode ? "Looking for a ranked match" : "Signing in");
    }

    void update_online() {
        m_server_online.update();
        for (const online_services::Event& event : m_server_online.events()) {
            on_server_online_event(event);
            if (m_accounts_check) {
                accounts_script(2, event);
            }
        }
        m_account.update();
        for (const player_account::Event& event : m_account.events()) {
            on_proof(event);
        }
        for (std::size_t i = 0; i < m_online.size(); ++i) {
            m_online[i].update();
            for (const online_services::Event& event : m_online[i].events()) {
                on_online_event(m_guests[i], event);
                if (m_lobby_play) {
                    lobby_script(i, event);
                }
                if (i == 0) {
                    show_social(event);
                    show_ranked(event);
                    show_kept(event);
                }
                if (m_accounts_check) {
                    accounts_script(i, event);
                }
            }
        }
    }

    // Tells the host who this guest is, once connected and signed in: a server with online
    // services checks the session, and knows the account a ban would keep out (ADR 0122).
    void say_hello(GuestEnd& guest) {
        const auto index = static_cast<std::size_t>(&guest - m_guests.data());
        const std::string& token = m_online[index].token();
        if (guest.said_hello || token.empty() || guest.host == 0 ||
            guest.replication.role() != runtime::Replication::Role::Guest) {
            return;
        }
        Writer writer;
        writer.put(Message::Hello);
        const auto* bytes = reinterpret_cast<const std::byte*>(token.data());
        writer.buffer().insert(writer.buffer().end(), bytes, bytes + token.size());
        (void)guest.network.send(guest.host, k_game_channel, net_transport::Delivery::Reliable,
                                 writer.bytes());
        guest.said_hello = true;
    }

    // What the server's own online services answered: who its players are, and bans.
    void on_server_online_event(const online_services::Event& event) {
        using online_services::EventKind;
        switch (event.kind) {
        case EventKind::PlayerVerified:
            if (m_seats.contains(event.ticket)) {
                m_anti_cheat.set_account(event.ticket, event.from.id);
                // Whose score a ranked match's report gives (ADR 0132).
                m_accounts[event.ticket] = event.from;
                ++m_verified;
                DREAM_LOG_INFO("Player {} is {}", seat_of(event.ticket) + 1, event.from.name);
            }
            break;
        case EventKind::Failed:
            // A session that isn't one, or online services out of reach: the player plays on,
            // though a ban couldn't reach their account. Or a ranked match's report or rematch
            // refused: the players see why, or play the rematch unrated.
            DREAM_LOG_WARNING("{}", event.message);
            if (event.ticket == k_data_ticket) {
                m_coins_sent.clear(); // Still owed: given with the next match's.
                break;
            }
            switch (std::exchange(m_services_asked, ServicesAsked::None)) {
            case ServicesAsked::Report:
                send_results({}, "Not rated: " + event.message);
                maybe_rematch();
                break;
            case ServicesAsked::Rematch:
                m_start_rematch = true;
                break;
            case ServicesAsked::None:
                break;
            }
            break;
        case EventKind::ResultRecorded:
            m_services_asked = ServicesAsked::None;
            m_rated = true;
            for (const online_services::PlayerResult& result : event.results) {
                DREAM_LOG_INFO("{} scored {}: rated {:.0f}, was {:.0f}", result.player.name,
                               result.score, result.after.value, result.before.value);
            }
            send_results(event.results, {});
            for (const online_services::PlayerResult& result : event.results) {
                // One for playing, and one for each point.
                m_coins_owed[result.player.id] += 1 + std::max(result.score, 0);
            }
            m_coin_tries = 0;
            give_coins();
            maybe_rematch();
            break;
        case EventKind::DataSaved:
            for (const online_services::DataEntry& entry : event.data) {
                DREAM_LOG_INFO("{} now has {} coins", entry.player, entry.value);
                m_coins[entry.player] = entry;
                if ((m_coins_owed[entry.player] -= m_coins_sent[entry.player]) == 0) {
                    m_coins_owed.erase(entry.player);
                }
            }
            m_coins_sent.clear();
            m_coin_tries = 0;
            give_coins();
            break;
        case EventKind::DataConflict:
            // Not the copies this server knew, such as the first time it meets a player: again,
            // over the ones there are.
            for (const online_services::DataEntry& entry : event.data) {
                m_coins[entry.player] = entry;
            }
            m_coins_sent.clear();
            if (++m_coin_tries < 5) {
                give_coins();
            }
            break;
        case EventKind::RematchReady:
            m_services_asked = ServicesAsked::None;
            m_start_rematch = true;
            break;
        case EventKind::Banned:
            if (event.ticket == 0) {
                DREAM_LOG_INFO("Banned {}", event.from.id);
            } else if (m_seats.contains(event.ticket)) {
                // A banned player doesn't play here.
                DREAM_LOG_INFO("Player {} is banned: {}", seat_of(event.ticket) + 1, event.message);
                const std::string reason = "Disconnected: " + event.message;
                if (m_anti_cheat.on_kick) {
                    m_anti_cheat.on_kick(event.ticket, reason);
                }
                m_host_network.disconnect(event.ticket);
            }
            break;
        default:
            break;
        }
    }

    // For checks: both guests sign in, become friends, and meet in a lobby that starts them on
    // this program's server, through the project's online services.
    void start_lobby_script() {
        for (runtime::OnlineServices& online : m_online) {
            online.sign_in();
        }
        m_lobby_script_began = std::chrono::steady_clock::now();
        set_status("Signing in");
    }

    // Whether a lobby's start failed for want of a server, which the relay can stand in for.
    [[nodiscard]] bool no_free_server(std::string_view message) const {
        return message.find("No server is free") != std::string_view::npos &&
               m_host_network.has_relay();
    }

    static std::string script_name(std::string_view prefix, std::string_view player) {
        std::string name(prefix);
        for (auto letter = player.rbegin(); letter != player.rend() && name.size() < 12; ++letter) {
            if (std::isalnum(static_cast<unsigned char>(*letter)) != 0) {
                name.push_back(*letter);
            }
        }
        return name;
    }

    void lobby_script(std::size_t i, const online_services::Event& event) {
        using online_services::EventKind;
        runtime::OnlineServices& me = m_online[i];
        runtime::OnlineServices& other = m_online[1 - i];
        switch (event.kind) {
        case EventKind::SignedIn:
            me.set_name(script_name(i == 0 ? "Ana-" : "Ben-", event.player));
            me.set_activity(online_services::Activity::Online);
            break;
        case EventKind::NameSet:
            m_named[i] = true;
            if (m_named[0] && m_named[1] && !m_asked[0]) {
                m_asked[0] = true;
                m_online[0].add_friend(m_online[1].name());
            }
            break;
        case EventKind::FriendAsked:
            if (i == 1 && !m_asked[1]) {
                m_asked[1] = true;
                me.add_friend(event.from.name);
            }
            break;
        case EventKind::FriendsChanged:
            if (i == 0 && !m_lobby_made &&
                std::ranges::any_of(event.friends, [](const online_services::Friend& f) {
                    return f.state == online_services::FriendState::Friend;
                })) {
                m_friends_made = true;
                m_lobby_made = true;
                me.create_lobby(online_services::LobbyDesc{.mode = std::string(k_mode)});
            }
            break;
        case EventKind::Invited:
            if (i == 1) {
                me.join_lobby(event.lobby.code);
            }
            break;
        case EventKind::LobbyChanged: {
            const auto& members = event.lobby.members;
            if (i == 0 && members.size() == 1 && !m_invited) {
                m_invited = true;
                me.invite(other.player());
            }
            if (members.size() == 2 && !m_ready_said[i]) {
                m_ready_said[i] = true;
                me.set_ready(true);
                if (i == 0) {
                    me.send_lobby_message("Ready when you are");
                }
            }
            if (i == 0 && members.size() == 2 && !m_started &&
                std::ranges::all_of(members, [](const online_services::LobbyMember& member) {
                    return member.ready;
                })) {
                m_started = true;
                me.start_lobby();
            }
            break;
        }
        case EventKind::LobbyMessage:
            if (i == 1 && event.text == "Ready when you are") {
                m_chat_heard = true;
            }
            break;
        case EventKind::MatchFound:
            ++m_lobby_matches;
            me.set_activity(online_services::Activity::Playing);
            // From signing in to both guests being given the server: a few seconds with Nakama's
            // realtime socket (ADR 0133), however seldom the services are asked.
            if (m_lobby_matches == 2) {
                m_lobby_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                                m_lobby_script_began)
                                      .count();
                m_lobby_realtime = m_online[0].realtime() && m_online[1].realtime();
            }
            break;
        case EventKind::Failed:
            DREAM_LOG_WARNING("Guest {}: {}", i + 1, event.message);
            if (i == 0 && no_free_server(event.message)) {
                begin_relay(0, RelayPlan::LobbyHost);
            }
            break;
        default:
            break;
        }
    }

    // Ranked matches (ADR 0132) ----------------------------------------------------------------

    // Whether this program serves ranked matches, which end, and whose results its online
    // services rate: a server of the ranked mode.
    [[nodiscard]] bool ranked_server() const {
        return serves() && m_mode == k_ranked_mode;
    }

    // A ranked match starts once both players are here, and again at a rematch.
    void begin_match() {
        m_match_ends_at = m_simulated_seconds + m_match_seconds;
        m_match_over = false;
        m_rated = false;
        m_rematch_asked.clear();
        m_services_asked = ServicesAsked::None;
        m_host_network.send_to_all(
            k_game_channel, Delivery::Reliable,
            Writer().put(Message::MatchStart).put(static_cast<float>(m_match_seconds)).bytes());
        DREAM_LOG_INFO("A ranked match of {:.0f} seconds starts", m_match_seconds);
    }

    // Each frame on a ranked server: the match ends when its time is up or every crate is down,
    // and a rematch both players asked for starts.
    void watch_match(runtime::App& app) {
        if (!ranked_server()) {
            return;
        }
        if (std::exchange(m_start_rematch, false)) {
            if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                DREAM_LOG_ERROR("{}", restarted.error().message);
            }
            if (m_seats.size() == k_seats) {
                begin_match();
            }
            return;
        }
        if (m_match_ends_at > 0.0 &&
            (m_simulated_seconds >= m_match_ends_at || all_crates_down())) {
            end_match(0);
        }
    }

    [[nodiscard]] bool all_crates_down() const {
        bool any = false;
        for (const auto [entity, target] : m_host.world->registry().view<Target>().each()) {
            if (!target.hit) {
                return false;
            }
            any = true;
        }
        return any;
    }

    // Gives the players the coins they are owed, both or neither (ADR 0150). Each save is worked
    // out from the copy the server last saw; if that isn't the one there now, DataConflict brings
    // it.
    void give_coins() {
        if (!m_coins_sent.empty() || m_coins_owed.empty() || !m_server_online.player_data()) {
            return;
        }
        std::vector<online_services::DataEntry> entries;
        for (const auto& [player, owed] : m_coins_owed) {
            if (entries.size() == online_services::k_most_data_saved) {
                break;
            }
            online_services::DataEntry entry = m_coins[player];
            entry.player = player;
            entry.kind = online_services::DataKind::Server;
            entry.key = k_coins;
            entry.value = std::to_string(std::strtoll(entry.value.c_str(), nullptr, 10) + owed);
            entries.push_back(std::move(entry));
            m_coins_sent[player] = owed;
        }
        m_server_online.save_player_data(k_data_ticket, entries);
    }

    // Ends the ranked match: the players see the scores, and the server reports them, each
    // player's by their account. One who left, `leaver`, loses: their score counts as -1.
    void end_match(net_transport::PeerId leaver) {
        m_match_ends_at = 0.0;
        m_match_over = true;
        m_host_network.send_to_all(
            k_game_channel, Delivery::Reliable,
            Writer().put(Message::MatchOver).put(m_scores[0]).put(m_scores[1]).bytes());
        DREAM_LOG_INFO("The ranked match ended {} to {}{}", m_scores[0], m_scores[1],
                       leaver != 0 ? std::format(": player {} left", seat_of(leaver) + 1)
                                   : std::string());
        std::vector<online_services::Score> scores;
        for (const auto& [peer, seat] : m_seats) {
            const auto account = m_accounts.find(peer);
            if (account == m_accounts.end()) {
                send_results({}, "Not rated: the server doesn't know who each player is");
                return;
            }
            scores.push_back(online_services::Score{
                .player = account->second.id,
                .score = peer == leaver ? -1 : m_scores[static_cast<std::size_t>(seat)]});
        }
        m_services_asked = ServicesAsked::Report;
        m_server_online.report_result(scores);
    }

    // Tells the players each one's rating before and after, by seat, or why the match wasn't rated.
    void send_results(std::span<const online_services::PlayerResult> results,
                      std::string_view note) {
        std::vector<std::pair<int, const online_services::PlayerResult*>> seated;
        for (const auto& [peer, seat] : m_seats) {
            const auto account = m_accounts.find(peer);
            for (const online_services::PlayerResult& result : results) {
                if (account != m_accounts.end() && result.player.id == account->second.id) {
                    seated.emplace_back(seat, &result);
                }
            }
        }
        Writer writer;
        writer.put(Message::Results).put(static_cast<std::uint8_t>(seated.size()));
        for (const auto& [seat, result] : seated) {
            writer.put(static_cast<std::uint8_t>(seat))
                .put(static_cast<float>(result->before.value))
                .put(static_cast<float>(result->after.value));
            put_text(writer, result->player.name);
        }
        put_text(writer, note);
        m_host_network.send_to_all(k_game_channel, Delivery::Reliable, writer.bytes());
    }

    // A player asks for a rematch: the other is told, and once both have, it starts.
    void ask_rematch(net_transport::PeerId peer) {
        if (!ranked_server() || !m_match_over || !m_seats.contains(peer)) {
            return;
        }
        m_rematch_asked.insert(peer);
        m_host_network.send_to_all(
            k_game_channel, Delivery::Reliable,
            Writer().put(Message::Rematch).put(static_cast<std::uint8_t>(seat_of(peer))).bytes());
        maybe_rematch();
    }

    // Once both players asked, and the report is answered: the services make the rematch, rated
    // as the first was, or without them the next match isn't rated.
    void maybe_rematch() {
        if (m_rematch_asked.size() < k_seats || m_services_asked != ServicesAsked::None ||
            m_start_rematch) {
            return;
        }
        if (!m_rated) {
            m_start_rematch = true;
            return;
        }
        std::vector<std::string> players;
        for (const net_transport::PeerId peer : m_rematch_asked) {
            players.push_back(m_accounts[peer].id);
        }
        m_services_asked = ServicesAsked::Rematch;
        m_server_online.request_rematch(players);
    }

    // A guest's "Rematch".
    void ask_for_rematch(GuestEnd& guest) {
        if (guest.host == 0 || !guest.match_over) {
            return;
        }
        (void)guest.network.send(guest.host, k_game_channel, Delivery::Reliable,
                                 Writer().put(Message::Rematch).bytes());
        if (plays_on_screen(guest)) {
            (void)m_interface.ui().set_text(m_results, "result_status",
                                            "Asked for a rematch: waiting for the other player");
        }
    }

    // The seconds a player's ranked match has left, in the corner, once a second.
    void show_clock() {
        const GuestEnd& guest = m_guests[0];
        if (!plays_on_screen(guest) || guest.match_ends_at <= 0.0) {
            m_clock_shown = -1;
            return;
        }
        const int left =
            std::max(0, static_cast<int>(std::ceil(guest.match_ends_at - m_simulated_seconds)));
        if (left != m_clock_shown) {
            m_clock_shown = left;
            (void)m_interface.ui().set_text(m_hud, "hint", std::format("{} s left", left));
        }
    }

    void show_results(bool shown) {
        m_results_shown = shown;
        if (shown) {
            m_interface.ui().show(m_results);
        } else {
            m_interface.ui().hide(m_results);
        }
    }

    // The standings: the player's recent ranked matches, and the leaderboard.
    void show_standings(bool shown) {
        m_standings_shown = shown;
        if (!shown) {
            m_interface.ui().hide(m_standings);
            return;
        }
        m_lobby_shown = false;
        m_interface.ui().hide(m_lobby);
        m_interface.ui().show(m_standings);
        if (m_online[0].player().empty()) {
            m_standings_after_sign_in = true;
            m_online[0].sign_in();
            standings_status("Signing in");
        } else {
            ask_for_standings();
        }
    }

    void ask_for_standings() {
        m_online[0].request_match_history(k_standings_shown);
        request_board(m_board_range);
        if (m_online[0].player_data()) {
            m_online[0].load_data(k_data_ticket);
        }
    }

    // Keeps which leaderboard the player looks at, for the next time, on any of their devices.
    void save_board_range() {
        if (!m_online[0].player_data()) {
            return;
        }
        m_board_saved.key = k_board;
        m_board_saved.value =
            m_board_range == online_services::LeaderboardRange::AroundMe ? "around" : "top";
        m_online[0].save_data(k_data_ticket, std::span(&m_board_saved, 1));
    }

    // What the services keep for this player: the coins, and the leaderboard to show.
    void show_data(std::span<const online_services::DataEntry> entries) {
        long long coins = 0;
        for (const online_services::DataEntry& entry : entries) {
            if (entry.kind == online_services::DataKind::Server && entry.key == k_coins) {
                coins = std::strtoll(entry.value.c_str(), nullptr, 10);
            } else if (entry.kind == online_services::DataKind::Player && entry.key == k_board) {
                m_board_saved = entry;
                const auto range = entry.value == "around"
                                       ? online_services::LeaderboardRange::AroundMe
                                       : online_services::LeaderboardRange::Top;
                if (range != m_board_range && !m_scripted) {
                    request_board(range);
                }
            }
        }
        m_coins_shown = coins;
        (void)m_interface.ui().set_text(m_standings, "coins", std::format("Coins: {}", coins));
    }

    // The ranked check ends once it has the history, both leaderboards and the kept data.
    void finish_ranked_script() {
        if (m_scripted && m_standings_asked && m_board_done && m_history_count >= 0 &&
            (m_data_kept || !m_online[0].player_data())) {
            m_script_done = true;
        }
    }

    void request_board(online_services::LeaderboardRange range) {
        m_board_range = range;
        m_online[0].request_leaderboard(k_ranked_mode, range, k_standings_shown);
    }

    void standings_status(const std::string& text) {
        DREAM_LOG_INFO("{}", text);
        (void)m_interface.ui().set_text(m_standings, "standings_status", text);
    }

    // A click on the standings or the results: whether it was one.
    bool on_ranked_click(const std::string& id) {
        if (id == "ranked" || id == "ranked_play") {
            play_online(k_ranked_mode);
        } else if (id == "standings") {
            show_standings(true);
        } else if (id == "standings_back") {
            show_lobby(true);
        } else if (id == "board_top") {
            request_board(online_services::LeaderboardRange::Top);
            save_board_range();
        } else if (id == "board_around") {
            request_board(online_services::LeaderboardRange::AroundMe);
            save_board_range();
        } else if (id == "rematch") {
            ask_for_rematch(m_guests[0]);
        } else if (id == "leave_match") {
            show_results(false);
            if (m_guests[0].host != 0) {
                m_guests[0].network.disconnect(m_guests[0].host);
            }
        } else {
            return false;
        }
        return true;
    }

    // What the player's online services said of ranked play: their matches and the leaderboard.
    void show_ranked(const online_services::Event& event) {
        using online_services::EventKind;
        const std::string& me = m_online[0].player();
        switch (event.kind) {
        case EventKind::SignedIn:
            if (std::exchange(m_standings_after_sign_in, false)) {
                standings_status("");
                ask_for_standings();
            }
            break;
        case EventKind::MatchHistory: {
            m_history_count = static_cast<int>(event.history.size());
            std::string lines;
            for (const online_services::PastMatch& past : event.history) {
                const auto mine = std::ranges::find_if(
                    past.players, [&](const auto& player) { return player.player.id == me; });
                const auto theirs = std::ranges::find_if(
                    past.players, [&](const auto& player) { return player.player.id != me; });
                if (mine == past.players.end() || theirs == past.players.end()) {
                    continue;
                }
                lines += std::format("{} {} to {} against {}: {:.0f}\n",
                                     mine->score > theirs->score   ? "Won"
                                     : mine->score < theirs->score ? "Lost"
                                                                   : "Drew",
                                     std::max(mine->score, 0), std::max(theirs->score, 0),
                                     theirs->player.name, mine->after.value);
            }
            (void)m_interface.ui().set_text(m_standings, "history",
                                            lines.empty() ? std::string("No ranked matches yet")
                                                          : lines);
            finish_ranked_script();
            break;
        }
        case EventKind::LeaderboardFound: {
            m_board_count = static_cast<int>(event.leaderboard.size());
            std::string lines;
            for (const online_services::LeaderboardEntry& entry : event.leaderboard) {
                m_around_me =
                    m_around_me || (m_board_range == online_services::LeaderboardRange::AroundMe &&
                                    entry.player.id == me);
                lines += std::format("{}. {} {:.0f}{}\n", entry.rank, entry.player.name,
                                     entry.rating.value, entry.player.id == me ? " (you)" : "");
            }
            (void)m_interface.ui().set_text(
                m_standings, "board", lines.empty() ? std::string("No one is ranked yet") : lines);
            DREAM_LOG_INFO("Leaderboard:\n{}", lines);
            // The check asks for the top, then the part around the player, and ends once it has
            // that and the history.
            if (m_scripted && m_standings_asked) {
                if (m_board_range == online_services::LeaderboardRange::Top) {
                    request_board(online_services::LeaderboardRange::AroundMe);
                } else {
                    m_board_done = true;
                    finish_ranked_script();
                }
            }
            break;
        }
        case EventKind::DataLoaded:
            show_data(event.data);
            m_data_kept = m_scripted && m_board_saved.value == "around";
            finish_ranked_script();
            break;
        case EventKind::DataSaved:
            m_board_saved = event.data.front();
            if (m_scripted) {
                m_online[0].load_data(k_data_ticket);
            }
            break;
        case EventKind::DataConflict:
            // Changed on another device since: the player's last choice, here, wins.
            m_board_saved.version = event.data.front().version;
            save_board_range();
            break;
        case EventKind::Failed:
            if (m_standings_shown) {
                standings_status(event.message);
            }
            if (m_scripted && m_standings_asked) {
                m_script_done = true;
            }
            break;
        default:
            break;
        }
    }

    // The player's own panel (ADR 0152): keeping them, getting one back, and deleting them
    // ---------

    void show_account(bool shown) {
        m_account_shown = shown;
        m_account_sure.clear();
        if (!shown) {
            m_interface.ui().hide(m_account_panel);
            // A code is shown while the panel is open, and never again.
            (void)m_interface.ui().set_text(m_account_panel, "account_code_text", "");
            return;
        }
        show_standings(false);
        m_interface.ui().show(m_account_panel);
        account_status("");
        m_online[0].request_accounts();
    }

    void account_status(const std::string& text) {
        (void)m_interface.ui().set_text(m_account_panel, "account_status", text);
    }

    // Whether the player pressed `button` twice in a row: what can't be undone asks first.
    bool sure(const std::string& button, const std::string& question) {
        if (m_account_sure == button) {
            m_account_sure.clear();
            return true;
        }
        m_account_sure = button;
        account_status(question);
        return false;
    }

    // Before another player takes this one's place: when this one couldn't be got back, asks.
    bool may_leave_player(const std::string& button) {
        return m_kept.recoverable() ||
               sure(button, "This player has no code or account, and would be lost. "
                            "Press again to go on.");
    }

    // A click on the player's panel, or on the button that opens it: whether it was one.
    bool on_account_click(const std::string& id) {
        runtime::OnlineServices& online = m_online[0];
        if (id == "account") {
            show_account(true);
        } else if (id == "account_back") {
            show_account(false);
            show_standings(true);
        } else if (id == "account_code") {
            online.request_recovery_code();
        } else if (id == "account_link") {
            ask_for_proof(ProofFor::Link);
        } else if (id == "account_use") {
            if (may_leave_player(id)) {
                online.sign_in_with_code(m_interface.ui()
                                             .value(m_account_panel, "account_typed")
                                             .value_or(std::string()));
            }
        } else if (id == "account_switch") {
            if (may_leave_player(id)) {
                ask_for_proof(ProofFor::SignIn);
            }
        } else if (id == "account_delete") {
            if (sure(id, "This deletes your player for good, with everything they "
                         "have. Press again to delete.")) {
                online.delete_player();
            }
        } else {
            return false;
        }
        return true;
    }

    // A store's proof is good once, so each use asks for a new one.
    void ask_for_proof(ProofFor use, std::size_t who = 0) {
        m_proof_for = use;
        m_proof_who = who;
        m_account.request_proof(player_account::Ask::Player);
    }

    void on_proof(const player_account::Event& event) {
        switch (event.kind) {
        case player_account::EventKind::Proved:
            if (m_proof_for == ProofFor::Link) {
                m_online[m_proof_who].link_account(event.proof);
            } else {
                m_online[m_proof_who].sign_in_with(event.proof);
            }
            break;
        case player_account::EventKind::Cancelled:
            account_status("");
            break;
        case player_account::EventKind::Failed:
            account_status(event.message);
            break;
        }
    }

    // What the services said of the player's accounts, on their panel.
    void show_kept(const online_services::Event& event) {
        using online_services::EventKind;
        ui::GameUi& ui = m_interface.ui();
        switch (event.kind) {
        case EventKind::AccountsFound:
            m_kept = event.accounts;
            (void)ui.set_text(
                m_account_panel, "account_kept",
                m_kept.recoverable()
                    ? std::format("{} can be got back on another device.", m_online[0].name())
                    : std::format("{} is only on this device: make a code, or link "
                                  "an account, to keep them.",
                                  m_online[0].name()));
            break;
        case EventKind::RecoveryCode:
            (void)ui.set_text(m_account_panel, "account_code_text", event.text);
            account_status("Write this code down, and show it to nobody: it is your "
                           "player. Any code before it no longer works.");
            m_online[0].request_accounts();
            break;
        case EventKind::AccountLinked:
            account_status("Your account is linked.");
            m_online[0].request_accounts();
            break;
        case EventKind::AccountInUse:
            account_status("That account already has another player. Use it to play "
                           "as them, or link another.");
            break;
        case EventKind::NoSuchPlayer:
            account_status(event.text.empty() ? "No player has that code."
                                              : "That account has no player yet.");
            break;
        case EventKind::SignedIn:
            if (m_account_shown) {
                (void)ui.set_text(m_account_panel, "account_code_text", "");
                (void)ui.set_value(m_account_panel, "account_typed", "");
                account_status(std::format("Playing as {}.", event.player_name));
                m_online[0].request_accounts();
            }
            break;
        case EventKind::PlayerDeleted:
            m_kept = {};
            m_coins_shown = 0;
            m_board_saved = {};
            if (m_account_shown) {
                show_lobby(true);
            }
            set_status("Your player was deleted. Playing online starts a new one.");
            break;
        case EventKind::Failed:
            if (m_account_shown) {
                account_status(event.message);
            }
            break;
        default:
            break;
        }
    }

    // The check "accounts": three devices, 0, 1 and 2, the last with the server's services. The
    // first's player saves something and links the account; the second, with a player of its own,
    // can't link it too, and signs in with it; the third finds the player by their code; and once
    // the first deletes them, the code finds nobody.
    void accounts_script(std::size_t who, const online_services::Event& event) {
        using online_services::EventKind;
        const auto step = [&](int number, std::size_t from, EventKind kind) {
            if (m_accounts_steps != number || who != from || event.kind != kind) {
                return false;
            }
            ++m_accounts_steps;
            DREAM_LOG_INFO("Accounts check: step {} done", m_accounts_steps);
            return true;
        };
        const std::string& player = m_online[0].player();
        if (event.kind == EventKind::Failed) {
            DREAM_LOG_ERROR("Accounts check, device {}: {}", who, event.message);
            m_script_done = true;
        } else if (step(0, 0, EventKind::SignedIn)) {
            const online_services::DataEntry entry{.key = std::string(k_board), .value = "around"};
            m_online[0].save_data(k_data_ticket, std::span(&entry, 1));
        } else if (step(1, 0, EventKind::DataSaved)) {
            ask_for_proof(ProofFor::Link, 0);
        } else if (step(2, 0, EventKind::AccountLinked)) {
            m_online[1].sign_in();
        } else if (event.player != player && step(3, 1, EventKind::SignedIn)) {
            ask_for_proof(ProofFor::Link, 1);
        } else if (step(4, 1, EventKind::AccountInUse)) {
            ask_for_proof(ProofFor::SignIn, 1);
        } else if (event.player == player && step(5, 1, EventKind::SignedIn)) {
            m_online[1].load_data(k_data_ticket);
        } else if (event.data.size() == 1 && event.data[0].value == "around" &&
                   step(6, 1, EventKind::DataLoaded)) {
            m_online[0].request_recovery_code();
        } else if (step(7, 0, EventKind::RecoveryCode)) {
            m_accounts_code = event.text;
            m_server_online.sign_in_with_code(m_accounts_code);
        } else if (event.player == player && step(8, 2, EventKind::SignedIn)) {
            m_online[0].delete_player();
        } else if (step(9, 0, EventKind::PlayerDeleted)) {
            m_online[1].sign_in_with_code(m_accounts_code);
        } else if (step(10, 1, EventKind::NoSuchPlayer)) {
            m_script_done = true;
        }
    }

    // The friends panel ------------------------------------------------------------------------

    void show_friends(bool shown) {
        m_friends_shown = shown;
        if (!shown) {
            m_interface.ui().hide(m_friends);
            return;
        }
        m_lobby_shown = false;
        m_interface.ui().hide(m_lobby);
        m_interface.ui().show(m_friends);
        if (m_online[0].player().empty()) {
            m_online[0].sign_in();
        }
        m_online[0].set_activity(m_online[0].lobby().has_value()
                                     ? online_services::Activity::InLobby
                                     : online_services::Activity::Online);
        refresh_social();
    }

    std::string field(std::string_view id) {
        return m_interface.ui().value(m_friends, id).value_or(std::string());
    }

    void friends_status(const std::string& text) {
        DREAM_LOG_INFO("{}", text);
        (void)m_interface.ui().set_text(m_friends, "friends_status", text);
    }

    // A click on the friends panel, or on the button that opens it: whether it was one.
    bool on_friends_click(const std::string& id) {
        runtime::OnlineServices& online = m_online[0];
        if (id == "friends") {
            show_friends(true);
        } else if (id == "back") {
            online.leave_lobby();
            online.set_activity(online_services::Activity::Online);
            show_lobby(true);
        } else if (id == "set_name") {
            online.set_name(field("name"));
        } else if (id == "add_friend") {
            online.add_friend(field("friend"));
            (void)m_interface.ui().set_value(m_friends, "friend", "");
        } else if (id == "make_lobby") {
            online.create_lobby(online_services::LobbyDesc{.mode = std::string(k_mode)});
        } else if (id == "join_lobby") {
            online.join_lobby(field("code"));
        } else if (id == "invite") {
            int invited = 0;
            for (const online_services::Friend& f : online.friends()) {
                if (f.state == online_services::FriendState::Friend &&
                    f.activity != online_services::Activity::Offline) {
                    online.invite(f.player.id);
                    ++invited;
                }
            }
            friends_status(invited == 0 ? "No friend is online to invite"
                                        : std::format("Invited {} friends", invited));
        } else if (id == "ready") {
            m_ready = !m_ready;
            online.set_ready(m_ready);
        } else if (id == "start") {
            online.start_lobby();
        } else if (id == "send") {
            const std::string text = field("chat_text");
            if (!text.empty()) {
                online.send_lobby_message(text);
                (void)m_interface.ui().set_value(m_friends, "chat_text", "");
            }
        } else if (id == "leave") {
            online.leave_lobby();
        } else {
            return false;
        }
        return true;
    }

    // What the player's online services said, on the friends panel.
    void show_social(const online_services::Event& event) {
        using online_services::EventKind;
        runtime::OnlineServices& online = m_online[0];
        switch (event.kind) {
        case EventKind::SignedIn:
        case EventKind::NameSet:
            (void)m_interface.ui().set_value(m_friends, "name", online.name());
            break;
        case EventKind::FriendAsked:
            friends_status(std::format("{} wants to be friends: add them to accept",
                                       event.from.name));
            break;
        case EventKind::Invited:
            (void)m_interface.ui().set_value(m_friends, "code", event.lobby.code);
            friends_status(std::format("{} invited you: press Join", event.from.name));
            break;
        case EventKind::LobbyChanged:
            online.set_activity(online_services::Activity::InLobby);
            break;
        case EventKind::LobbyMessage:
            m_chat.push_back(std::format("{}: {}", event.from.name, event.text));
            if (m_chat.size() > 3) {
                m_chat.erase(m_chat.begin());
            }
            break;
        case EventKind::LobbyLeft:
            m_chat.clear();
            m_ready = false;
            online.set_activity(online_services::Activity::Online);
            friends_status(event.message);
            break;
        case EventKind::Failed:
            friends_status(event.message);
            if (!m_scripted && no_free_server(event.message)) {
                friends_status("No server is free: hosting the match through the relay");
                begin_relay(0, RelayPlan::LobbyHost);
            }
            break;
        default:
            break;
        }
        refresh_social();
    }

    void refresh_social() {
        if (!m_friends_shown) {
            return;
        }
        runtime::OnlineServices& online = m_online[0];
        std::string friends;
        for (const online_services::Friend& f : online.friends()) {
            const char* state = "";
            switch (f.state) {
            case online_services::FriendState::Friend:
                state = f.activity == online_services::Activity::Online    ? "online"
                        : f.activity == online_services::Activity::InLobby ? "in a lobby"
                        : f.activity == online_services::Activity::Playing ? "playing"
                                                                            : "offline";
                break;
            case online_services::FriendState::Asked:
                state = "asked";
                break;
            case online_services::FriendState::AskedYou:
                state = "wants to be friends";
                break;
            case online_services::FriendState::Blocked:
                state = "blocked";
                break;
            }
            friends += std::format("{}: {}\n", f.player.name, state);
        }
        (void)m_interface.ui().set_text(m_friends, "friend_list",
                                        friends.empty() ? std::string("No friends yet") : friends);
        std::string lobby = "Not in a lobby";
        if (const auto& shown = online.lobby(); shown.has_value()) {
            lobby = std::format("Lobby {}:\n", shown->code);
            for (const online_services::LobbyMember& member : shown->members) {
                lobby += std::format("{}{}{}\n", member.player.name,
                                     member.player.id == shown->owner ? " (owner)" : "",
                                     member.ready ? ", ready" : "");
            }
        }
        (void)m_interface.ui().set_text(m_friends, "lobby_info", lobby);
        std::string chat;
        for (const std::string& line : m_chat) {
            chat += line + "\n";
        }
        (void)m_interface.ui().set_text(m_friends, "chat", chat);
    }

    void on_online_event(GuestEnd& guest, const online_services::Event& event) {
        using online_services::EventKind;
        const auto index = static_cast<std::size_t>(&guest - m_guests.data());
        switch (event.kind) {
        case EventKind::SignedIn:
            DREAM_LOG_INFO("Signed in as {} ({})", event.player_name, event.player);
            say_hello(guest);
            if (m_relay_wait[index].after_sign_in) {
                m_relay_wait[index].after_sign_in = false;
                request_relay_ticket(index);
            }
            break;
        case EventKind::RelayTicket:
            on_relay_ticket(index, event);
            break;
        case EventKind::MatchFound: {
            ++m_online_matches;
            show_friends(false);
            if (!event.match.relay.empty()) {
                // The lobby's owner hosts the room; the others join it, checking the owner's key.
                const auto& lobby = m_online[index].lobby();
                const bool owner = lobby.has_value()
                                       ? lobby->owner == m_online[index].player()
                                       : m_host_network.relay_room() == event.match.relay;
                if (owner) {
                    break;
                }
                GuestEnd& joining = joiner(index);
                if (const core::Result<void> pinned =
                        joining.network.set_server_key(event.match.server_key);
                    !pinned.has_value()) {
                    set_status(std::format("Couldn't join: {}", pinned.error().message));
                    break;
                }
                DREAM_LOG_INFO("The lobby plays in room {} on the relay", event.match.relay);
                begin_relay(index, RelayPlan::Join, event.match.relay);
                break;
            }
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
            m_relay_wait[index] = RelayWait{};
            if (m_cheat && &guest == &m_guests[1] && event.message.find("Banned") != std::string::npos) {
                m_ban_refused = true;
            }
            break;
        case EventKind::Cancelled:
            set_status("Stopped looking for a match");
            break;
        case EventKind::UpdateRequired:
            m_update_required = event.text;
            set_status(std::format("Version {} or newer is needed: update the game", event.text));
            break;
        default:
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
            if (ranked_server() && m_seats.size() == k_seats && m_match_ends_at == 0.0 &&
                !m_match_over) {
                begin_match();
            }
            break;
        }
        case Event::Kind::Disconnected:
            DREAM_LOG_INFO("Player {} left", seat_of(event.peer) + 1);
            // Leaving a running ranked match loses it.
            if (ranked_server() && m_match_ends_at > 0.0 && m_seats.contains(event.peer)) {
                end_match(event.peer);
            }
            m_accounts.erase(event.peer);
            m_rematch_asked.erase(event.peer);
            m_seats.erase(event.peer);
            m_server_online.set_server_players(static_cast<std::uint32_t>(m_seats.size()));
            set_status(serves()                          ? std::format("{} players here", m_seats.size())
                       : m_host_network.waiting(event.peer) ? std::string("The other player didn't come back: you win")
                                                            : std::string("The other player left"));
            // A server's next players get a fresh round.
            if (serves() && m_seats.empty()) {
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
                m_match_over = false;
                m_start_rematch = false;
            }
            break;
        case Event::Kind::Received: {
            if (event.channel != k_game_channel) {
                break;
            }
            Reader reader(event.data);
            const auto message = reader.get<Message>();
            // A ranked match's scores aren't for a player to clear: a restart is for others.
            if (message == Message::Rematch) {
                ask_rematch(event.peer);
            } else if (message == Message::Restart && !ranked_server()) {
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
            } else if (message == Message::Hello && m_server_online.social() &&
                       event.data.size() > 1 && event.data.size() <= 4097) {
                // Who the player is, from their session: the account a ban would keep out.
                const std::string token(reinterpret_cast<const char*>(event.data.data()) + 1,
                                        event.data.size() - 1);
                m_server_online.verify_player(event.peer, token);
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
            guest.said_hello = false;
            say_hello(guest);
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
            guest.match_ends_at = 0.0;
            guest.match_over = false;
            if (&guest == &m_guests[0]) {
                show_results(false);
                (void)m_interface.ui().set_class(m_hud, "restart", "ranked", false);
            }
            if (const std::string problem = guest.network.version_problem(); !problem.empty()) {
                m_version_problem = problem;
            }
            // A cheater kicked from a server with online services is banned: matchmaking refuses.
            if (m_cheat && &guest == &m_guests[1] && !guest.kicked.empty() &&
                m_online[1].available()) {
                m_online[1].find_match(k_mode);
            }
            if (m_role == Role::Guest) {
                m_role = Role::Alone;
                guest.side.world.reset();
                // A fresh round of the player's own.
                if (core::Result<void> restarted = restart_host(app); !restarted.has_value()) {
                    DREAM_LOG_ERROR("{}", restarted.error().message);
                }
                show_lobby(true);
                set_status(!guest.kicked.empty() ? guest.kicked
                           : guest.network.waiting(event.peer) ? std::string("The host didn't come back")
                                                               : std::string("The host left"));
            } else if (playing_one) {
                const bool through_relay = guest.network.relay() != nullptr &&
                                           guest.network.relayed(event.peer) &&
                                           !guest.network.relay_problem().empty();
                set_status(!guest.network.version_problem().empty()
                               ? guest.network.version_problem()
                           : through_relay ? guest.network.relay_problem()
                           : m_joining     ? std::string("Looking for a match on this network")
                                           : std::string("No host answered there"));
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
        case Message::MatchStart: {
            const auto seconds = reader.get<float>();
            if (!reader.ok() || !(seconds > 0.0f)) {
                break;
            }
            guest.match_ends_at = m_simulated_seconds + seconds;
            guest.match_over = false;
            ++guest.matches_started;
            if (plays_on_screen(guest)) {
                show_results(false);
                (void)m_interface.ui().set_class(m_hud, "restart", "ranked", true);
                set_status(std::format(
                    "A ranked match of {:.0f} seconds: knock the most crates down", seconds));
            }
            break;
        }
        case Message::MatchOver: {
            const auto first = reader.get<std::int32_t>();
            const auto second = reader.get<std::int32_t>();
            if (!reader.ok()) {
                break;
            }
            guest.match_ends_at = 0.0;
            guest.match_over = true;
            guest.final_scores = {first, second};
            DREAM_LOG_INFO("The ranked match ended: {}", outcome(guest.final_scores, guest.seat));
            if (plays_on_screen(guest)) {
                show_results(true);
                auto& ui = m_interface.ui();
                (void)ui.set_text(m_results, "result_title",
                                  outcome(guest.final_scores, guest.seat));
                (void)ui.set_text(m_results, "result_lines", "Rating the match");
                (void)ui.set_text(m_results, "result_status", "");
            }
            break;
        }
        case Message::Results:
            on_results(guest, reader);
            break;
        case Message::Rematch: {
            const auto seat = reader.get<std::uint8_t>();
            if (reader.ok() && seat != guest.seat && plays_on_screen(guest)) {
                (void)m_interface.ui().set_text(m_results, "result_status",
                                                "The other player wants a rematch");
            }
            break;
        }
        case Message::Restart:
        case Message::Hello:
            break;
        }
    }

    // Whether `guest` is the one a player plays on this screen.
    [[nodiscard]] bool plays_on_screen(const GuestEnd& guest) const {
        return m_role == Role::Guest && &guest == &m_guests[0];
    }

    // Each player's rating before and after the match, or why it wasn't rated.
    void on_results(GuestEnd& guest, Reader& reader) {
        const auto count = reader.get<std::uint8_t>();
        std::string lines;
        int rated = 0;
        for (std::uint8_t i = 0; i < count && i < k_seats && reader.ok(); ++i) {
            const auto seat = reader.get<std::uint8_t>();
            const auto before = reader.get<float>();
            const auto after = reader.get<float>();
            const std::string name = read_text(reader);
            if (!reader.ok()) {
                break;
            }
            const long change = std::lround(after) - std::lround(before);
            lines += std::format("{}: {:.0f} to {:.0f}, {}{}\n", seat == guest.seat ? "You" : name,
                                 before, after, change >= 0 ? "+" : "", change);
            ++rated;
        }
        const std::string note = read_text(reader);
        if (!reader.ok()) {
            return;
        }
        ++guest.results_seen;
        if (rated > 0) {
            ++m_ranked_results;
        }
        DREAM_LOG_INFO("Results: {}", rated > 0 ? lines : note);
        if (plays_on_screen(guest)) {
            (void)m_interface.ui().set_text(m_results, "result_lines", rated > 0 ? lines : note);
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
            // After a ranked match ends, the scores stay as they were.
            if (Target* const target = registry.try_get<Target>(other);
                target != nullptr && !target->hit && !(ranked_server() && m_match_over)) {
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
            if (m_role == Role::Alone && m_guests[0].host == 0) {
                start_hosting(Role::Host);
            }
        } else if (event.element_id == "join") {
            start_joining({});
        } else if (event.element_id == "host_online") {
            if (m_role == Role::Alone && m_guests[0].host == 0) {
                begin_relay(0, RelayPlan::Host);
            }
        } else if (event.element_id == "join_address") {
            std::string address =
                m_interface.ui().value(m_lobby, "address").value_or(std::string());
            if (address.empty()) {
                set_status("Type a room's code, or the address of a host or a server, first");
            } else if (runtime::relay::valid_code(address) && m_guests[0].network.has_relay()) {
                // A room's code, from a player who hosts online.
                for (char& letter : address) {
                    letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
                }
                m_role = Role::Alone;
                m_joining = false;
                begin_relay(0, RelayPlan::Join, address);
            } else {
                start_joining(address);
            }
        } else if (event.element_id == "online") {
            play_online(k_mode);
        } else if (on_friends_click(event.element_id) || on_ranked_click(event.element_id) ||
                   on_account_click(event.element_id)) {
            // The friends panel's, the standings' and the results', or the player's own.
        } else if (event.element_id == "alone") {
            m_joining = false;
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
                if (!m_guest_version.empty() && !m_version_problem.empty() &&
                    (!m_online[0].available() || !m_update_required.empty())) {
                    m_script_done = true;
                    return;
                }
                // A server that never answers ends the check, failing it. Friends and a lobby take
                // longer: what friends do is told each few seconds.
                const double limit = m_lobby_play ? 60.0 : 20.0;
                if (m_simulated_seconds > limit) {
                    DREAM_LOG_ERROR("Not every end joined within {} seconds", limit);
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
        // A drop in the middle of the match: the player's end, or the host's, loses its network,
        // connects again, and the match goes on.
        if (!m_interrupt.empty() && at(2.0)) {
            runtime::Network& network = m_interrupt == "host" ? m_host_network : m_guests[0].network;
            network.interrupt(m_interrupt_seconds);
        }
        if (!m_interrupt.empty() && at(4.0 + m_interrupt_seconds)) {
            if (const std::optional<runtime::CameraRay> ray = runtime::camera_ray(
                    *m_guests[0].side.world, size, {middle_x * 0.7f, aim_y});
                ray.has_value()) {
                guest_throw(m_guests[0], ray->origin, ray->direction);
            }
        }
        if (at(m_interrupt.empty() ? 7.0 : 10.0 + m_interrupt_seconds)) {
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
            m_crates_compared = true;
            m_script_done = !m_ranked_play;
        }
        if (m_ranked_play) {
            ranked_script(now);
        }
        m_script_seconds = now;
    }

    // For the ranked check (ADR 0132): once the crates are compared, each guest asks for a rematch
    // after the first match's results; after the second's, the first guest asks for its history,
    // and the leaderboard's top, then the part around it.
    void ranked_script(double now) {
        if (now > 120.0) {
            DREAM_LOG_ERROR("The ranked matches didn't end within 120 seconds");
            m_script_done = true;
            return;
        }
        if (!m_crates_compared) {
            return;
        }
        for (GuestEnd& guest : m_guests) {
            if (guest.results_seen == 1 && guest.rematches_asked == 0 && guest.host != 0) {
                ++guest.rematches_asked;
                ask_for_rematch(guest);
            }
        }
        if (!m_standings_asked && m_guests[0].results_seen >= 2 && m_guests[1].results_seen >= 2) {
            m_standings_asked = true;
            m_online[0].request_match_history(k_standings_shown);
            request_board(online_services::LeaderboardRange::Top);
            if (m_online[0].player_data()) {
                m_board_saved.key = k_board;
                m_board_saved.value = "around";
                m_online[0].save_data(k_data_ticket, std::span(&m_board_saved, 1));
            }
        }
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
            // By the time gone by and not by the frame, so a slow computer's is a flood too.
            const int due = static_cast<int>((now - 0.3) * 2400.0);
            for (; m_flooded < due; ++m_flooded) {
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
    // Friends and lobbies (ADR 0122): the panel, and for checks, the script that plays it.
    ui::DocumentHandle m_friends{};
    bool m_friends_shown = false;
    std::vector<std::string> m_chat;
    bool m_ready = false;
    bool m_lobby_play = false;
    std::array<bool, k_seats> m_named{};
    std::array<bool, k_seats> m_asked{};
    bool m_lobby_made = false;
    bool m_invited = false;
    std::array<bool, k_seats> m_ready_said{};
    bool m_started = false;
    bool m_friends_made = false;
    bool m_chat_heard = false;
    std::chrono::steady_clock::time_point m_lobby_script_began;
    double m_lobby_seconds = 0.0;
    bool m_lobby_realtime = false;
    int m_lobby_matches = 0;
    int m_verified = 0;
    bool m_ban_refused = false;
    bool m_speed_hack = false;
    int m_fast_throws = 0;
    int m_flooded = 0;
    // The relay (ADR 0123): what waits for each player's ticket, and the room this program hosts.
    bool m_relay_check = false;
    std::string m_relay_region;
    // For checks: whose network drops in the middle of the match, and for how long.
    std::string m_interrupt;
    double m_interrupt_seconds = 3.0;
    std::string m_guest_version;
    std::string m_version_problem;
    std::string m_update_required;
    bool m_saw_wait = false;
    std::uint64_t m_states_at_return = 0;
    int m_countdown_shown = -1;
    std::array<RelayWait, k_seats> m_relay_wait;
    bool m_relay_hosting = false;
    // Whether the lobby starts on the room, once the relay gives it.
    bool m_relay_lobby = false;
    std::string m_relay_room_told;
    std::string m_relay_problem_told;
    // For checks, a relay in the program.
    runtime::Network m_relay_network;
    std::optional<runtime::RelayServer> m_relay_server;
    // Ranked matches (ADR 0132). A server's: its mode, a match's length, when it ends (0 while
    // none runs), whether it has, its players' accounts, who asked for a rematch, and what it
    // waits for from its online services.
    std::string m_mode{k_mode};
    double m_match_seconds = k_match_seconds;
    double m_match_ends_at = 0.0;
    bool m_match_over = false;
    bool m_rated = false;
    bool m_start_rematch = false;
    std::map<net_transport::PeerId, online_services::Player> m_accounts;
    std::set<net_transport::PeerId> m_rematch_asked;
    ServicesAsked m_services_asked = ServicesAsked::None;
    // Each player's coins as last seen, those still to give, and those in the save under way.
    std::map<std::string, online_services::DataEntry> m_coins;
    std::map<std::string, std::int64_t> m_coins_owed;
    std::map<std::string, std::int64_t> m_coins_sent;
    int m_coin_tries = 0;
    // A player's: the results and the standings, and the clock shown.
    ui::DocumentHandle m_results{};
    ui::DocumentHandle m_standings{};
    bool m_results_shown = false;
    // The player's own panel (ADR 0152): how they can be got back, what a proof was asked for, and
    // the button to press again.
    runtime::PlayerAccount m_account;
    ui::DocumentHandle m_account_panel{};
    bool m_account_shown = false;
    online_services::LinkedAccounts m_kept;
    std::string m_account_sure;
    ProofFor m_proof_for = ProofFor::Link;
    std::size_t m_proof_who = 0;
    bool m_accounts_check = false;
    int m_accounts_steps = 0;
    std::string m_accounts_code;
    bool m_standings_shown = false;
    bool m_standings_after_sign_in = false;
    online_services::LeaderboardRange m_board_range = online_services::LeaderboardRange::Top;
    online_services::DataEntry m_board_saved;
    long long m_coins_shown = 0;
    int m_clock_shown = -1;
    // For the ranked check: what its guests saw.
    bool m_ranked_play = false;
    // For the secrets check (ADR 0135).
    bool m_secrets = false;
    bool m_crates_compared = false;
    bool m_standings_asked = false;
    bool m_board_done = false;
    bool m_data_kept = false;
    int m_ranked_results = 0;
    int m_history_count = -1;
    int m_board_count = 0;
    bool m_around_me = false;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ArcadeDuo>();
}
