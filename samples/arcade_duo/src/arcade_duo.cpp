// Dream Arcade for two players on one network (ADR 0114). One player hosts: their game runs the
// physics, and sends the guest what the world looks like twenty times a second, unreliably. The
// other joins, found by a search of the local network or at the address in dream.toml: their game
// only shows what it was sent, and sends its throws to the host. Throws, scores and restarts are
// reliable. Each player scores the crates their own balls knock first.
//
// The guest shows the latest picture it got. Smoothing it, and showing a guest's own throw before
// the host answers, is the next step's work: net_replication.
//
// [duo] role = "both" plays both ends in one program, for checks: the host's world is drawn, and
// the guest's is compared with it at the end.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/game.h"
#include "dream/runtime/network.h"
#include "dream/runtime/physics_3d.h"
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
// Throws, scores and restarts, in order.
constexpr std::uint8_t k_ordered = 0;
// Pictures of the world and hits, where only the latest matters.
constexpr std::uint8_t k_latest = 1;
constexpr double k_snapshot_seconds = 0.05;
// Crates are numbered from 1, balls from here.
constexpr std::uint32_t k_first_ball = 1000;
constexpr std::size_t k_most_balls = 20;

enum class Message : std::uint8_t { Throw = 1, Snapshot, Scores, Restart, Hit };

enum class Role : std::uint8_t { Alone, Host, Guest, Both };

// Messages are numbers one after another, as the machine keeps them: every platform the engine
// runs on puts the low byte first.
class Writer {
public:
    template <typename T> Writer& put(T value) {
        std::array<std::byte, sizeof(T)> raw{};
        std::memcpy(raw.data(), &value, sizeof(T));
        m_bytes.insert(m_bytes.end(), raw.begin(), raw.end());
        return *this;
    }
    Writer& put(Vec3 value) {
        return put(value.x).put(value.y).put(value.z);
    }
    Writer& put(Quat value) {
        return put(value.x).put(value.y).put(value.z).put(value.w);
    }
    [[nodiscard]] std::span<const std::byte> bytes() const {
        return m_bytes;
    }

private:
    std::vector<std::byte> m_bytes;
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : m_bytes(bytes) {}

    template <typename T> T get() {
        T value{};
        if (m_at + sizeof(T) > m_bytes.size()) {
            m_ok = false;
            return value;
        }
        std::memcpy(&value, m_bytes.data() + m_at, sizeof(T));
        m_at += sizeof(T);
        return value;
    }
    Vec3 vec3() {
        const auto x = get<float>();
        const auto y = get<float>();
        const auto z = get<float>();
        return Vec3{x, y, z};
    }
    Quat quat() {
        Quat value;
        value.x = get<float>();
        value.y = get<float>();
        value.z = get<float>();
        value.w = get<float>();
        return value;
    }
    [[nodiscard]] bool ok() const {
        return m_ok;
    }

private:
    std::span<const std::byte> m_bytes;
    std::size_t m_at = 0;
    bool m_ok = true;
};

// A crate worth a point to whoever's ball hits it first.
struct Target {
    bool hit = false;
};

// A thrown ball, and whose: 0 for the host, 1 for the guest.
struct Thrown {
    int owner = 0;
};

// The number both ends know a moving thing by.
struct NetId {
    std::uint32_t id = 0;
};

core::Result<void> read_target(runtime::ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({}); !known.has_value()) {
        return known;
    }
    context.world.registry().emplace<Target>(context.entity);
    return {};
}

// One end's world, with its moving things by number.
struct Side {
    std::unique_ptr<runtime::World> world;
    std::map<std::uint32_t, runtime::Entity> entities;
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
              m_host_network.initialize(app), m_guest_network.initialize(app)}) {
            if (!ready.has_value()) {
                return ready;
            }
        }
        if (core::Result<void> ready = m_interface.initialize(app, m_renderer);
            !ready.has_value()) {
            return ready;
        }
        app.scenes().register_component("target", &read_target);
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
            m_physics.step(static_cast<float>(step_seconds));
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto delta = static_cast<float>(time.delta_seconds);
        m_sound_cooldown = std::max(m_sound_cooldown - delta, 0.0f);
        m_interface.update(app, delta);

        m_host_network.update();
        m_guest_network.update();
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
            m_snapshot_wait -= time.delta_seconds;
            if (m_snapshot_wait <= 0.0 && !m_host_network.peers().empty()) {
                m_snapshot_wait = k_snapshot_seconds;
                send_snapshot();
            }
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
        const std::string report = std::format(
            "duo: peers={} snapshots={} crates_match={} scores={}:{} balls={} round_trip_ms={:.0f}",
            m_host_network.peers().size(), m_snapshots, m_crates_match ? "yes" : "no", m_scores[0],
            m_scores[1], m_guest_balls, m_guest_network.stats(peer).round_trip_ms);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
        m_host_network.close();
        m_guest_network.close();
    }

private:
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

    // Numbers the scene's moving things by name, so both ends number them alike.
    static void number(Side& side) {
        side.entities.clear();
        runtime::Registry& registry = side.world->registry();
        std::vector<std::pair<std::string, runtime::Entity>> named;
        for (const auto [entity, name, body] :
             registry.view<runtime::Name, runtime::RigidBody3D>().each()) {
            if (body.desc.motion == physics3d::MotionType::Dynamic) {
                named.emplace_back(name.value, entity);
            }
        }
        std::ranges::sort(named);
        std::uint32_t id = 1;
        for (const auto& [name, entity] : named) {
            registry.emplace_or_replace<NetId>(entity, NetId{id});
            side.entities.emplace(id++, entity);
        }
    }

    core::Result<void> load(runtime::App& app, Side& side) {
        core::Result<std::unique_ptr<runtime::World>> world =
            app.scenes().load("assets:/scenes/range.toml");
        if (!world.has_value()) {
            return world.error();
        }
        side.world = std::move(world).value();
        number(side);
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
        if (!m_host_network.peers().empty()) {
            m_host_network.send_to_all(k_ordered, Delivery::Reliable,
                                       Writer().put(Message::Restart).bytes());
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
            Reader reader(event.data);
            const auto message = reader.get<Message>();
            if (message == Message::Throw) {
                const Vec3 origin = reader.vec3();
                const Vec3 direction = reader.vec3();
                if (reader.ok()) {
                    spawn_ball(origin, direction, 1);
                }
            } else if (message == Message::Restart) {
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
            m_last_snapshot = 0;
            if (core::Result<void> loaded = load(app, m_guest); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
                return;
            }
            if (m_role != Role::Both) {
                m_role = Role::Guest;
                m_physics.attach(nullptr);
                show_lobby(false);
                set_status("Joined: knock the crates down first");
            }
            break;
        case Event::Kind::Disconnected:
            m_guest_peer = 0;
            if (m_role == Role::Guest) {
                m_role = Role::Alone;
                m_guest.world.reset();
                m_guest.entities.clear();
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
            on_guest_message(app, event);
            break;
        }
    }

    void on_guest_message(runtime::App& app, const Event& event) {
        Reader reader(event.data);
        switch (reader.get<Message>()) {
        case Message::Snapshot:
            apply_snapshot(reader);
            break;
        case Message::Scores: {
            const auto host = reader.get<std::int32_t>();
            const auto guest = reader.get<std::int32_t>();
            if (reader.ok() && m_role == Role::Guest) {
                m_scores = {host, guest};
            }
            break;
        }
        case Message::Restart:
            m_last_snapshot = 0;
            if (core::Result<void> loaded = load(app, m_guest); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
            }
            break;
        case Message::Hit: {
            const Vec3 point = reader.vec3();
            if (reader.ok() && m_role == Role::Guest) {
                play_hit(point);
            }
            break;
        }
        case Message::Throw:
            break;
        }
    }

    void send_snapshot() {
        Writer writer;
        writer.put(Message::Snapshot).put(++m_sequence);
        runtime::Registry& registry = m_host.world->registry();
        auto moving = registry.view<NetId, runtime::Transform>();
        std::uint16_t count = 0;
        for (const runtime::Entity entity : moving) {
            (void)entity;
            ++count;
        }
        writer.put(count);
        for (const auto [entity, id, transform] : moving.each()) {
            writer.put(id.id).put(transform.position).put(transform.rotation);
        }
        m_host_network.send_to_all(k_latest, Delivery::Unreliable, writer.bytes());
    }

    void apply_snapshot(Reader& reader) {
        if (m_guest.world == nullptr) {
            return;
        }
        const auto sequence = reader.get<std::uint32_t>();
        const auto count = reader.get<std::uint16_t>();
        // Unreliable messages can arrive out of order: an older picture is dropped.
        if (!reader.ok() || sequence <= m_last_snapshot) {
            return;
        }
        m_last_snapshot = sequence;
        ++m_snapshots;
        runtime::Registry& registry = m_guest.world->registry();
        std::set<std::uint32_t> present;
        for (std::uint16_t i = 0; i < count; ++i) {
            const auto id = reader.get<std::uint32_t>();
            const Vec3 position = reader.vec3();
            const Quat rotation = reader.quat();
            if (!reader.ok()) {
                return;
            }
            present.insert(id);
            auto found = m_guest.entities.find(id);
            if (found == m_guest.entities.end()) {
                if (id < k_first_ball) {
                    continue;
                }
                found = m_guest.entities.emplace(id, make_ball(*m_guest.world)).first;
                ++m_guest_balls;
            }
            runtime::Transform& transform = registry.get<runtime::Transform>(found->second);
            transform.position = position;
            transform.rotation = rotation;
        }
        // A ball the host no longer has is gone.
        for (auto it = m_guest.entities.begin(); it != m_guest.entities.end();) {
            if (it->first >= k_first_ball && !present.contains(it->first)) {
                m_guest.world->destroy_entity(it->second);
                it = m_guest.entities.erase(it);
            } else {
                ++it;
            }
        }
    }

    runtime::Entity make_ball(runtime::World& world) {
        const runtime::Entity ball = world.create_entity();
        world.registry().get<runtime::Transform>(ball).scale = Vec3{0.3f, 0.3f, 0.3f};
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
            send_throw(ray->origin, ray->direction);
            m_audio.play(m_throw_sound, audio::PlayDesc{.volume = 0.7f});
        } else {
            spawn_ball(ray->origin, ray->direction, 0);
        }
    }

    void send_throw(Vec3 origin, Vec3 direction) {
        if (m_guest_peer == 0) {
            return;
        }
        if (const core::Result<void> sent =
                m_guest_network.send(m_guest_peer, k_ordered, Delivery::Reliable,
                                     Writer().put(Message::Throw).put(origin).put(direction).bytes());
            !sent.has_value()) {
            DREAM_LOG_WARNING("The throw wasn't sent: {}", sent.error().message);
        }
    }

    void spawn_ball(Vec3 origin, Vec3 direction, int owner) {
        runtime::Registry& registry = m_host.world->registry();
        const runtime::Entity ball = make_ball(*m_host.world);
        registry.get<runtime::Transform>(ball).position = origin + direction * 1.5f;
        registry.emplace<Thrown>(ball, Thrown{owner});
        const std::uint32_t id = k_first_ball + m_next_ball++;
        registry.emplace<NetId>(ball, NetId{id});

        runtime::RigidBody3D body;
        body.desc.shape = physics3d::SphereShape{0.3f};
        body.desc.mass = 3.0f;
        body.desc.restitution = 0.3f;
        body.desc.linear_velocity = direction * 20.0f + Vec3{0.0f, 1.5f, 0.0f};
        body.desc.continuous_collision = true;
        registry.emplace<runtime::RigidBody3D>(ball, body);
        if (m_role != Role::Both || owner == 0) {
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
            m_host_network.send_to_all(k_latest, Delivery::Unreliable,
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
            k_ordered, Delivery::Reliable,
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
                    (void)m_guest_network.send(m_guest_peer, k_ordered, Delivery::Reliable,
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
                send_throw(ray->origin, ray->direction);
            }
        }
        if (at(1.2)) {
            // The host's at the left tower, aimed high, since the ball drops on the way.
            const Vec3 camera{0.0f, 3.5f, 12.0f};
            const Vec3 to = Vec3{-3.0f, 2.8f, -1.0f} - camera;
            spawn_ball(camera, to * (1.0f / std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z)), 0);
        }
        if (at(7.0)) {
            m_crates_match = crates_match();
            m_script_done = true;
        }
        m_script_seconds = m_simulated_seconds;
    }

    // Whether the guest sees every crate where the host has it.
    bool crates_match() {
        if (m_guest.world == nullptr || m_host.entities.empty()) {
            return false;
        }
        for (const auto& [id, host_entity] : m_host.entities) {
            const auto guest = m_guest.entities.find(id);
            if (guest == m_guest.entities.end()) {
                return false;
            }
            const Vec3 a = m_host.world->registry().get<runtime::Transform>(host_entity).position;
            const Vec3 b = m_guest.world->registry().get<runtime::Transform>(guest->second).position;
            const Vec3 apart = a - b;
            if (apart.x * apart.x + apart.y * apart.y + apart.z * apart.z > 0.05f * 0.05f) {
                DREAM_LOG_ERROR("Crate {} is at ({}, {}, {}) for the host, but ({}, {}, {}) for "
                                "the guest",
                                id, a.x, a.y, a.z, b.x, b.y, b.z);
                return false;
            }
        }
        return true;
    }

    // Declared before the interfaces, which must be destroyed first.
    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::Audio m_audio;
    runtime::UserInterface m_interface;
    // One end each; a program uses both only with [duo] role = "both".
    runtime::Network m_host_network;
    runtime::Network m_guest_network;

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
    std::uint32_t m_sequence = 0;
    std::uint32_t m_last_snapshot = 0;
    std::uint32_t m_next_ball = 0;
    int m_snapshots = 0;
    int m_guest_balls = 0;
    double m_snapshot_wait = 0.0;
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
