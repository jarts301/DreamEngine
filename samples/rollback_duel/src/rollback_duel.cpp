// A duel for two players kept in step by rollback (ADR 0120): each player's program runs the whole
// fight from both players' inputs, and only inputs are sent. A player's own moves show at once; the
// other's are guessed, and when a guess turns out wrong the fight goes back and plays again to the
// present, which a player sees as the other fighter jumping a little.
//
// The fight is deterministic: its state is integers and core::Fixed numbers, its randomness a
// core::DeterministicRandom kept in the state, and its clock the frame. It's drawn from the state
// with untextured sprites, so the sample has no art.
//
// One player hosts, and the other joins, found by a search of the local network or at an address.
// Controls: move with A and D or the arrows, jump with W, the up arrow or Space, and punch with J,
// Enter or a gamepad's west button. On a touch screen, the four quarters of the screen's bottom
// half, from the left: left, right, jump and punch.
//
// [duel] role skips the lobby: "host", "join" or "practice", against a fighter that stands still.
// For checks, "both" plays a host and a guest in one program, scripted, and compares their fights.

#include "dream/core/log.h"
#include "dream/core/math/fixed.h"
#include "dream/runtime/anti_cheat.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/network.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/rollback.h"
#include "dream/runtime/sprites.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using core::Fixed;
using core::FixedVec2;
using core::Vec3;
using core::Vec4;
using net_transport::Delivery;
using net_transport::Event;

namespace {

constexpr std::uint16_t k_default_port = 27016;
constexpr const char* k_game = "dream_rollback_duel";
// The game's own messages; rollback has its channel.
constexpr std::uint8_t k_game_channel = 0;
static_assert(k_game_channel != runtime::Rollback::k_channel);
constexpr std::byte k_start{'S'};

// Buttons, as bits of a player's one-byte input.
constexpr std::uint8_t k_left = 1;
constexpr std::uint8_t k_right = 2;
constexpr std::uint8_t k_jump = 4;
constexpr std::uint8_t k_punch = 8;

// The fight's rules, in world units and frames, sixty a second.
const Fixed k_arena_half_width = Fixed::from_int(8);
const Fixed k_half_width = Fixed::ratio(1, 2);
const Fixed k_height = Fixed::from_int(2);
const Fixed k_run = Fixed::ratio(12, 100);
const Fixed k_jump_speed = Fixed::ratio(36, 100);
const Fixed k_gravity = Fixed::ratio(18, 1000);
const Fixed k_friction = Fixed::ratio(85, 100);
const Fixed k_reach = Fixed::ratio(13, 10);
const Fixed k_knockback = Fixed::ratio(25, 100);
const Fixed k_knock_lift = Fixed::ratio(15, 100);
constexpr std::int32_t k_health = 100;
constexpr std::int32_t k_punch_frames = 22;
constexpr std::int32_t k_punch_hits_from = 6;
constexpr std::int32_t k_punch_hits_to = 10;
constexpr std::int32_t k_stun_frames = 18;
constexpr std::int32_t k_between_rounds = 90;

struct Fighter {
    FixedVec2 position;
    FixedVec2 velocity;
    std::int32_t facing = 1;
    std::int32_t health = k_health;
    // Frames since the punch started, 0 when not punching.
    std::int32_t punch = 0;
    std::int32_t stun = 0;
    // The punch has hit already.
    std::int32_t landed = 0;
    // Last frame's buttons, so a punch starts when its button goes down.
    std::uint8_t buttons = 0;
};

// Everything that rolls back.
struct Fight {
    std::array<Fighter, 2> fighters;
    std::array<std::int32_t, 2> wins{};
    // Frames until the next round, after a fighter falls; 0 while fighting.
    std::int32_t between = 0;
    std::int32_t hits = 0;
    core::DeterministicRandom random{0x2545f491u};

    // In place from the start, so the fighters stand apart before a match too.
    Fight() { start_round(); }

    void start_round() {
        for (std::size_t i = 0; i < fighters.size(); ++i) {
            Fighter& fighter = fighters[i];
            const std::uint8_t buttons = fighter.buttons;
            fighter = Fighter{};
            fighter.buttons = buttons;
            fighter.position = {Fixed::from_int(i == 0 ? -4 : 4), Fixed{}};
            fighter.facing = i == 0 ? 1 : -1;
        }
    }

    void save(runtime::NetWriter& writer) const {
        for (const Fighter& f : fighters) {
            writer.put(f.position.x).put(f.position.y).put(f.velocity.x).put(f.velocity.y);
            writer.put(f.facing).put(f.health).put(f.punch).put(f.stun).put(f.landed).put(f.buttons);
        }
        writer.put(wins[0]).put(wins[1]).put(between).put(hits).put(random.state);
    }

    bool load(runtime::NetReader& reader) {
        for (Fighter& f : fighters) {
            f.position.x = reader.fixed();
            f.position.y = reader.fixed();
            f.velocity.x = reader.fixed();
            f.velocity.y = reader.fixed();
            f.facing = reader.get<std::int32_t>();
            f.health = reader.get<std::int32_t>();
            f.punch = reader.get<std::int32_t>();
            f.stun = reader.get<std::int32_t>();
            f.landed = reader.get<std::int32_t>();
            f.buttons = reader.get<std::uint8_t>();
        }
        wins[0] = reader.get<std::int32_t>();
        wins[1] = reader.get<std::int32_t>();
        between = reader.get<std::int32_t>();
        hits = reader.get<std::int32_t>();
        random.state = reader.get<std::uint32_t>();
        return reader.ok() && reader.at_end();
    }

    // One frame, from each fighter's buttons. Returns whether a punch landed, for a sound.
    bool advance(std::array<std::uint8_t, 2> buttons) {
        if (between > 0) {
            if (--between == 0) {
                start_round();
            }
            for (std::size_t i = 0; i < fighters.size(); ++i) {
                fighters[i].buttons = buttons[i];
            }
            return false;
        }
        bool landed = false;
        for (std::size_t i = 0; i < fighters.size(); ++i) {
            Fighter& self = fighters[i];
            Fighter& other = fighters[1 - i];
            const std::uint8_t pressed = buttons[i] & static_cast<std::uint8_t>(~self.buttons);
            self.buttons = buttons[i];
            const bool grounded = self.position.y <= Fixed{};
            if (self.stun > 0) {
                --self.stun;
            } else if (self.punch == 0) {
                Fixed run{};
                if ((buttons[i] & k_left) != 0) {
                    run -= k_run;
                }
                if ((buttons[i] & k_right) != 0) {
                    run += k_run;
                }
                if (grounded) {
                    self.velocity.x = run;
                }
                if ((pressed & k_jump) != 0 && grounded) {
                    self.velocity.y = k_jump_speed;
                }
                if ((pressed & k_punch) != 0) {
                    self.punch = 1;
                    self.landed = 0;
                }
                self.facing = other.position.x < self.position.x ? -1 : 1;
            }
            if (self.punch > 0) {
                if (self.punch >= k_punch_hits_from && self.punch <= k_punch_hits_to &&
                    self.landed == 0 && reaches(self, other)) {
                    self.landed = 1;
                    // From 8 to 12: the random numbers roll back with the rest.
                    other.health -= 8 + static_cast<std::int32_t>(random.below(5));
                    other.stun = k_stun_frames;
                    other.punch = 0;
                    other.velocity = {k_knockback * self.facing, k_knock_lift};
                    ++hits;
                    landed = true;
                }
                if (++self.punch > k_punch_frames) {
                    self.punch = 0;
                }
            }
        }
        for (Fighter& fighter : fighters) {
            fighter.velocity.y -= k_gravity;
            fighter.position += fighter.velocity;
            if (fighter.position.y <= Fixed{}) {
                fighter.position.y = Fixed{};
                fighter.velocity.y = Fixed{};
                if (fighter.stun > 0) {
                    fighter.velocity.x *= k_friction;
                }
            }
            fighter.position.x = core::clamp(fighter.position.x, -k_arena_half_width + k_half_width,
                                             k_arena_half_width - k_half_width);
        }
        push_apart();
        for (std::size_t i = 0; i < fighters.size(); ++i) {
            if (fighters[i].health <= 0) {
                ++wins[1 - i];
                between = k_between_rounds;
            }
        }
        return landed;
    }

    [[nodiscard]] static bool reaches(const Fighter& self, const Fighter& other) {
        const Fixed ahead = (other.position.x - self.position.x) * self.facing;
        const Fixed rise = core::abs(other.position.y - self.position.y);
        return ahead > Fixed{} && ahead <= k_reach && rise < k_height;
    }

    // Fighters standing in each other step back, each half the overlap.
    void push_apart() {
        Fighter& a = fighters[0];
        Fighter& b = fighters[1];
        const Fixed gap = core::abs(a.position.x - b.position.x);
        const Fixed overlap = k_half_width * 2 - gap;
        if (overlap <= Fixed{} || core::abs(a.position.y - b.position.y) >= k_height) {
            return;
        }
        const Fixed half = overlap / 2;
        const bool a_left = a.position.x < b.position.x ||
                            (a.position.x == b.position.x && a.facing > 0);
        a.position.x += a_left ? -half : half;
        b.position.x += a_left ? half : -half;
    }

    [[nodiscard]] std::uint64_t checksum() const {
        runtime::NetWriter writer;
        save(writer);
        return runtime::Rollback::checksum(writer.bytes());
    }
};

std::uint8_t buttons_of(std::span<const std::byte> input) {
    return input.empty() ? 0 : static_cast<std::uint8_t>(input[0]);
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

// One player's program: its connection, its rollback and its fight. A program plays one, or for
// checks, two.
struct End {
    runtime::Network network;
    runtime::Rollback rollback;
    // Reports inputs the other player sent from further ahead than a game can be, and desyncs
    // (ADR 0121). After what it watches, so it stops first.
    runtime::AntiCheat anti_cheat;
    Fight fight;
    // The other player's peer, once connected.
    net_transport::PeerId other = 0;
    std::uint8_t player = 0;
    // For the desync check: this end's fight differs from frame desync_at on.
    std::optional<std::uint32_t> desync_at;
};

class RollbackDuel final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        const std::string role(config.get_string("duel.role").value_or(""));
        m_address = std::string(config.get_string("duel.address").value_or(""));
        m_bind = std::string(config.get_string("duel.bind").value_or(""));
        m_port = static_cast<std::uint16_t>(config.get_int("duel.port").value_or(k_default_port));
        m_scripted = config.get_bool("duel.scripted").value_or(false);
        m_script_frames =
            static_cast<std::uint32_t>(config.get_int("duel.script_frames").value_or(900));
        if (const std::optional<std::int64_t> at = config.get_int("duel.desync_at")) {
            m_ends[1].desync_at = static_cast<std::uint32_t>(*at);
        }
        // For checks: the second player's network goes at this frame for a while (ADR 0128).
        m_interrupt_at = static_cast<std::uint32_t>(config.get_int("duel.interrupt_at").value_or(0));
        m_interrupt_seconds = config.get_float("duel.interrupt_seconds").value_or(3.0);

        for (core::Result<void> ready :
             {m_renderer.initialize(app), m_ends[0].network.initialize(app),
              m_ends[1].network.initialize(app),
              m_ends[0].rollback.initialize(app, m_ends[0].network),
              m_ends[1].rollback.initialize(app, m_ends[1].network)}) {
            if (!ready.has_value()) {
                return ready;
            }
        }
        for (End& end : m_ends) {
            if (core::Result<void> ready = end.anti_cheat.initialize(app, end.network);
                !ready.has_value()) {
                return ready;
            }
            end.anti_cheat.watch(end.rollback);
            attach(end);
        }
        if (core::Result<void> ready = m_interface.initialize(app, m_renderer);
            !ready.has_value()) {
            return ready;
        }
        if (core::Result<void> loaded = load_interface(); !loaded.has_value()) {
            return loaded;
        }
        m_ui_events = app.events().subscribe<runtime::UiEventPublished>(
            [this](const runtime::UiEventPublished& published) { on_ui_event(published.event); });
        make_world();

        if (role == "host") {
            start_hosting();
        } else if (role == "join") {
            start_joining(m_address);
        } else if (role == "practice") {
            start_practice();
        } else if (role == "both") {
            start_hosting();
            m_both = true;
            connect(m_ends[1], m_bind.empty() ? std::string("127.0.0.1") : m_bind,
                    m_ends[0].network.port());
        } else if (!role.empty()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("[duel] role '{}' isn't one of host, join, practice and "
                                           "both",
                                           role)};
        }
        return {};
    }

    void on_fixed_update(runtime::App& /*app*/, double /*step_seconds*/) override {
        if (m_practice) {
            const std::array<std::uint8_t, 2> buttons{m_buttons, 0};
            (void)m_ends[0].fight.advance(buttons);
            return;
        }
        for (std::size_t i = 0; i < m_ends.size(); ++i) {
            End& end = m_ends[i];
            if (!end.rollback.playing()) {
                continue;
            }
            const std::uint8_t buttons = m_scripted ? script_buttons(end) : m_buttons;
            const std::byte input{buttons};
            end.rollback.step(std::span<const std::byte>(&input, 1));
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto delta = static_cast<float>(time.delta_seconds);
        m_interface.update(app, delta);
        m_buttons = read_buttons(app);

        for (End& end : m_ends) {
            end.network.update();
            end.rollback.update();
            end.anti_cheat.update();
            for (const runtime::Network::Change& change : end.network.changes()) {
                // The fight waits by itself: rollback plays no further ahead than its inputs.
                if (change.kind == runtime::Network::Change::Kind::Waiting) {
                    m_waited = true;
                    set_status("The other player dropped: waiting for them");
                } else {
                    set_status("The other player is back");
                }
            }
        }
        if (m_interrupt_at > 0 && !m_interrupted && m_ends[1].rollback.frame() >= m_interrupt_at) {
            m_interrupted = true;
            m_ends[1].network.interrupt(m_interrupt_seconds);
        }
        for (std::size_t i = 0; i < m_ends.size(); ++i) {
            for (const Event& event : m_ends[i].network.events()) {
                on_event(m_ends[i], i == 0, event);
            }
        }
        search_again(delta);
        for (End& end : m_ends) {
            if (end.rollback.playing() && end.rollback.disconnected()) {
                end.rollback.stop();
                // The lobby again, as at the start: a host there hosts no more until it is asked.
                end.network.close();
                end.other = 0;
                set_status("The other player left");
                show_lobby(true);
            }
        }
        show_fight();
        if (m_scripted) {
            check_script(app, time.delta_seconds);
        }
        if (app.input().was_pressed("quit")) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.012f, 0.016f, 0.035f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        End& host = m_ends[0];
        End& guest = m_ends[1];
        const runtime::Rollback::Stats a = host.rollback.stats();
        const runtime::Rollback::Stats b = guest.rollback.stats();
        const std::string report = std::format(
            "duel: frames={} rollbacks={} replayed={} waits={} paced={} checksums={} desyncs={} "
            "same_state={} wins={}:{} hits={} round_trip_ms={:.0f} encrypted={} cheat_reports={} "
            "returns={} waited={}",
            std::min(host.rollback.frame(), m_both ? guest.rollback.frame() : host.rollback.frame()),
            a.backend.rollbacks + b.backend.rollbacks,
            a.backend.replayed_frames + b.backend.replayed_frames,
            a.backend.waits + b.backend.waits, a.paced + b.paced,
            a.backend.checksums_compared + b.backend.checksums_compared,
            a.backend.desyncs + b.backend.desyncs, m_same_state ? "yes" : "no",
            host.fight.wins[0], host.fight.wins[1], host.fight.hits,
            host.other != 0 ? host.network.stats(host.other).round_trip_ms : 0.0,
            host.network.encrypted() ? "yes" : "no",
            host.anti_cheat.stats().reports + guest.anti_cheat.stats().reports,
            returns(host) + returns(guest), m_waited ? "yes" : "no");
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    static std::uint64_t returns(End& end) {
        return end.network.reconnecting() != nullptr ? end.network.reconnecting()->returns() : 0;
    }

    void attach(End& end) {
        end.rollback.on_save = [&end](runtime::NetWriter& writer) { end.fight.save(writer); };
        end.rollback.on_load = [&end](runtime::NetReader& reader) { return end.fight.load(reader); };
        // A game with sounds would start them only when not `replaying`: a frame played again
        // already started its own.
        end.rollback.on_advance = [&end](std::uint32_t frame,
                                         std::span<const std::vector<std::byte>> inputs,
                                         bool /*replaying*/) {
            (void)end.fight.advance({buttons_of(inputs[0]), buttons_of(inputs[1])});
            if (end.desync_at.has_value() && frame >= *end.desync_at) {
                // What a game that isn't deterministic does: this end's fight drifts.
                end.fight.fighters[0].position.x += Fixed::from_raw(1);
            }
        };
    }

    // Each end's own made-up player: buttons held for six frames at a time, chosen from the frame
    // and the player alone, so a check plays the same fight however the network delays it. Blue
    // walks right more often than left, and red left, so they meet; both punch often.
    static std::uint8_t script_buttons(const End& end) {
        const std::uint32_t block = end.rollback.frame() / 6;
        core::DeterministicRandom random{(block * 2654435761u) ^ (end.player * 97u + 1u)};
        random.next();
        std::uint8_t buttons = 0;
        const std::uint32_t walk = random.below(4);
        const std::uint8_t toward = end.player == 0 ? k_right : k_left;
        const std::uint8_t away = end.player == 0 ? k_left : k_right;
        buttons |= walk < 2 ? toward : walk == 2 ? away : 0;
        buttons |= random.below(6) == 0 ? k_jump : 0;
        buttons |= random.below(2) == 0 ? k_punch : 0;
        return buttons;
    }

    // The check plays script_frames frames, then compares the two fights at that frame once both
    // know every input before it.
    void check_script(runtime::App& app, double seconds) {
        if (!m_both) {
            return;
        }
        const std::uint32_t target = m_script_frames;
        m_script_seconds += seconds;
        const std::optional<std::uint64_t> a = m_ends[0].rollback.confirmed_checksum(target);
        const std::optional<std::uint64_t> b = m_ends[1].rollback.confirmed_checksum(target);
        if (a.has_value() && b.has_value()) {
            m_same_state = *a == *b;
            app.request_quit();
        } else if (m_script_seconds > 60.0) {
            DREAM_LOG_ERROR("The two ends didn't both reach frame {} within a minute", target);
            app.request_quit();
        }
    }

    std::uint8_t read_buttons(runtime::App& app) const {
        const runtime::InputActions& input = app.input();
        std::uint8_t buttons = 0;
        buttons |= input.is_down("left") ? k_left : 0;
        buttons |= input.is_down("right") ? k_right : 0;
        buttons |= input.is_down("jump") ? k_jump : 0;
        buttons |= input.is_down("punch") ? k_punch : 0;
        if (input.is_down("touch") && !m_interface_shown) {
            const auto pointer = input.pointer_position();
            const platform::SurfaceSize size = app.surface_size();
            if (size.width > 0 && pointer.y > static_cast<float>(size.height) * 0.5f) {
                const auto quarter = static_cast<int>(pointer.x * 4.0f / static_cast<float>(size.width));
                buttons |= std::array<std::uint8_t, 4>{k_left, k_right, k_jump, k_punch}
                    [static_cast<std::size_t>(std::clamp(quarter, 0, 3))];
            }
        }
        return buttons;
    }

    core::Result<void> load_interface() {
        ui::GameUi& ui = m_interface.ui();
        for (const char* font :
             {"assets:/fonts/LatoLatin-Regular.ttf", "assets:/fonts/LatoLatin-Bold.ttf"}) {
            if (core::Result<void> loaded = ui.load_font(font); !loaded.has_value()) {
                return loaded;
            }
        }
        core::Result<ui::DocumentHandle> hud = ui.load_document("assets:/ui/duel_hud.rml");
        if (!hud.has_value()) {
            return hud.error();
        }
        core::Result<ui::DocumentHandle> lobby = ui.load_document("assets:/ui/duel_lobby.rml");
        if (!lobby.has_value()) {
            return lobby.error();
        }
        m_hud = hud.value();
        m_lobby = lobby.value();
        ui.show(m_hud);
        show_lobby(!m_scripted);
        (void)ui.set_value(m_lobby, "address", m_address);
        return {};
    }

    void make_world() {
        m_world = std::make_unique<runtime::World>();
        runtime::Registry& registry = m_world->registry();
        const runtime::Entity camera = m_world->create_entity("camera");
        registry.get<runtime::Transform>(camera).position = Vec3{0.0f, 3.5f, 0.0f};
        registry.emplace<runtime::Camera2D>(camera,
                                            runtime::Camera2D{.height = 9.0f, .min_width = 18.0f});
        const auto rectangle = [&](std::string_view name, Vec3 position, core::Vec2 size, Vec4 color,
                                   std::int32_t layer, core::Vec2 pivot) {
            const runtime::Entity entity = m_world->create_entity(name);
            registry.get<runtime::Transform>(entity).position = position;
            runtime::SpriteRenderer sprite;
            sprite.size = size;
            sprite.color = color;
            sprite.layer = layer;
            sprite.pivot = pivot;
            registry.emplace<runtime::SpriteRenderer>(entity, sprite);
            return entity;
        };
        rectangle("floor", Vec3{0.0f, 0.0f, 0.0f}, core::Vec2{16.0f, 1.5f},
                  Vec4{0.05f, 0.06f, 0.09f, 1.0f}, 0, core::Vec2{0.5f, 1.0f});
        // Linear colors: a strong blue and a strong red.
        const std::array<Vec4, 2> colors{Vec4{0.04f, 0.2f, 1.0f, 1.0f},
                                         Vec4{1.0f, 0.06f, 0.04f, 1.0f}};
        for (std::size_t i = 0; i < 2; ++i) {
            m_bodies[i] = rectangle(std::format("fighter_{}", i), Vec3{}, core::Vec2{1.0f, 2.0f},
                                    colors[i], 2, core::Vec2{0.5f, 0.0f});
            m_fists[i] = rectangle(std::format("fist_{}", i), Vec3{}, core::Vec2{0.6f, 0.4f},
                                   Vec4{1.0f, 0.75f, 0.1f, 1.0f}, 3, core::Vec2{0.5f, 0.5f});
            const float side = i == 0 ? -1.0f : 1.0f;
            rectangle(std::format("bar_back_{}", i), Vec3{side * 7.5f, 6.6f, 0.0f},
                      core::Vec2{6.0f, 0.4f}, Vec4{0.1f, 0.1f, 0.12f, 1.0f}, 4,
                      core::Vec2{i == 0 ? 0.0f : 1.0f, 0.5f});
            m_bars[i] = rectangle(std::format("bar_{}", i), Vec3{side * 7.5f, 6.6f, 0.0f},
                                  core::Vec2{6.0f, 0.4f}, colors[i], 5,
                                  core::Vec2{i == 0 ? 0.0f : 1.0f, 0.5f});
        }
    }

    // Draws the fight this program shows: its own player's.
    void show_fight() {
        const Fight& fight = m_ends[0].rollback.playing() || m_practice ? m_ends[0].fight
                             : m_ends[1].rollback.playing()           ? m_ends[1].fight
                                                                      : m_ends[0].fight;
        runtime::Registry& registry = m_world->registry();
        for (std::size_t i = 0; i < 2; ++i) {
            const Fighter& fighter = fight.fighters[i];
            const Vec3 at{fighter.position.x.to_float(), fighter.position.y.to_float(), 0.0f};
            registry.get<runtime::Transform>(m_bodies[i]).position = at;
            runtime::SpriteRenderer& body = registry.get<runtime::SpriteRenderer>(m_bodies[i]);
            body.color.w = fighter.stun > 0 && (fighter.stun / 3) % 2 == 0 ? 0.5f : 1.0f;
            const bool punching = fighter.punch >= k_punch_hits_from && fighter.punch <= k_punch_hits_to;
            registry.get<runtime::Transform>(m_fists[i]).position =
                Vec3{at.x + static_cast<float>(fighter.facing) * 1.0f, at.y + 1.3f, 0.0f};
            registry.get<runtime::SpriteRenderer>(m_fists[i]).color.w = punching ? 1.0f : 0.0f;
            registry.get<runtime::SpriteRenderer>(m_bars[i]).size.x =
                6.0f * static_cast<float>(std::max(fighter.health, 0)) / static_cast<float>(k_health);
        }
        m_world->update_transforms();
        if (m_interface.is_initialized()) {
            (void)m_interface.ui().set_text(m_hud, "wins",
                                            std::format("{} : {}", fight.wins[0], fight.wins[1]));
        }
    }

    void start_hosting() {
        End& end = m_ends[0];
        const core::Result<void> hosting = end.network.host(
            net_transport::HostDesc{.address = m_bind, .port = m_port, .max_peers = 1, .game = k_game});
        if (!hosting.has_value()) {
            set_status(std::format("Couldn't host: {}", hosting.error().message));
            return;
        }
        end.player = 0;
        show_lobby(false);
        set_status(std::format("Waiting for a player on port {}", end.network.port()));
    }

    void start_joining(const std::string& address) {
        End& end = m_ends[0];
        end.player = 1;
        if (!address.empty()) {
            const auto [host, port] = split_address(address, m_port);
            connect(end, host, port);
            return;
        }
        m_searching = true;
        m_search_wait = 0.0f;
        show_lobby(false);
        set_status("Looking for a match on this network");
    }

    void start_practice() {
        m_practice = true;
        m_ends[0].fight = Fight{};
        m_ends[0].fight.start_round();
        show_lobby(false);
        set_status("Practice: the red fighter stands still");
    }

    void connect(End& end, const std::string& address, std::uint16_t port) {
        const core::Result<net_transport::PeerId> peer =
            end.network.connect(net_transport::ConnectDesc{.address = address, .port = port});
        if (!peer.has_value()) {
            set_status(std::format("Couldn't join: {}", peer.error().message));
            return;
        }
        end.player = 1;
        end.other = peer.value();
        show_lobby(false);
        set_status(std::format("Joining {} on port {}", address, port));
    }

    void search_again(float delta) {
        if (!m_searching || m_ends[0].other != 0) {
            return;
        }
        m_search_wait -= delta;
        if (m_search_wait <= 0.0f) {
            m_search_wait = 1.0f;
            if (const core::Result<void> searched = m_ends[0].network.search(
                    net_transport::SearchDesc{.port = m_port, .game = k_game});
                !searched.has_value()) {
                set_status(std::format("Couldn't search: {}", searched.error().message));
                m_searching = false;
            }
        }
    }

    void on_event(End& end, bool first, const Event& event) {
        switch (event.kind) {
        case Event::Kind::Found:
            if (first && m_searching && end.other == 0) {
                m_searching = false;
                connect(end, event.address, event.port);
            }
            break;
        case Event::Kind::Connected:
            // The host starts the match, and tells the other player to.
            if (end.player == 0 && !end.rollback.playing()) {
                end.other = event.peer;
                (void)end.network.send(end.other, k_game_channel, Delivery::Reliable,
                                       std::span<const std::byte>(&k_start, 1));
                start_match(end);
            }
            break;
        case Event::Kind::Received:
            if (event.channel == k_game_channel && end.player == 1 && event.peer == end.other &&
                !event.data.empty() && event.data[0] == k_start && !end.rollback.playing()) {
                start_match(end);
            }
            break;
        case Event::Kind::Disconnected:
            if (event.peer == end.other && !end.rollback.playing() && first) {
                end.other = 0;
                set_status("Couldn't reach the other player");
                show_lobby(true);
            }
            break;
        }
    }

    void start_match(End& end) {
        end.fight = Fight{};
        end.fight.start_round();
        const std::array<net_transport::PeerId, 2> peers =
            end.player == 0 ? std::array<net_transport::PeerId, 2>{0, end.other}
                            : std::array<net_transport::PeerId, 2>{end.other, 0};
        if (core::Result<void> started = end.rollback.start(peers, end.player);
            !started.has_value()) {
            set_status(std::format("Couldn't start: {}", started.error().message));
            return;
        }
        set_status(end.player == 0 ? "You are blue" : "You are red");
    }

    void on_ui_event(const ui::UiEvent& event) {
        if (event.kind != ui::UiEvent::Kind::Click) {
            return;
        }
        if (event.element_id == "host") {
            start_hosting();
        } else if (event.element_id == "join") {
            start_joining({});
        } else if (event.element_id == "join_address") {
            const std::string address =
                m_interface.ui().value(m_lobby, "address").value_or(std::string());
            if (address.empty()) {
                set_status("Type the host's address first");
            } else {
                start_joining(address);
            }
        } else if (event.element_id == "practice") {
            start_practice();
        }
    }

    void show_lobby(bool shown) {
        m_interface_shown = shown;
        if (!m_interface.is_initialized()) {
            return;
        }
        if (shown) {
            // The lobby shows the status itself.
            (void)m_interface.ui().set_text(m_hud, "hint", "");
            m_interface.ui().show(m_lobby);
        } else {
            m_interface.ui().hide(m_lobby);
        }
    }

    void set_status(const std::string& text) {
        DREAM_LOG_INFO("{}", text);
        if (m_interface.is_initialized()) {
            (void)m_interface.ui().set_text(m_lobby, "status", text);
            if (!m_interface_shown) {
                (void)m_interface.ui().set_text(m_hud, "hint", text);
            }
        }
    }

    runtime::Renderer m_renderer;
    runtime::UserInterface m_interface;
    runtime::Subscription m_ui_events;
    ui::DocumentHandle m_hud;
    ui::DocumentHandle m_lobby;
    std::unique_ptr<runtime::World> m_world;
    std::array<runtime::Entity, 2> m_bodies{};
    std::array<runtime::Entity, 2> m_fists{};
    std::array<runtime::Entity, 2> m_bars{};
    // The first end is this program's player; the second plays only in checks.
    std::array<End, 2> m_ends;
    std::string m_address;
    std::string m_bind;
    std::uint16_t m_port = k_default_port;
    std::uint8_t m_buttons = 0;
    bool m_interface_shown = true;
    bool m_searching = false;
    float m_search_wait = 0.0f;
    bool m_practice = false;
    bool m_scripted = false;
    bool m_both = false;
    std::uint32_t m_interrupt_at = 0;
    double m_interrupt_seconds = 3.0;
    bool m_interrupted = false;
    bool m_waited = false;
    bool m_same_state = false;
    std::uint32_t m_script_frames = 900;
    double m_script_seconds = 0.0;
    std::int64_t m_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<RollbackDuel>();
}
