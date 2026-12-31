// A level in parts (docs/guides/levels.md): four rooms in a row, each a scene of its own. The
// Level loads those near the hero while the game runs, and takes the others away. A door opens
// when the hero comes near, but only once the rooms on both of its sides are there.
//
// Rooms behind closed doors aren't drawn, and each is as the hero left it when they come back: what
// was pushed about, the lamp that the switch in the hall turns off, and the ball there to take.
//
// Controls: WASD or the left stick walk, the mouse or the right stick look, Shift or the left
// shoulder runs, E or the bottom button uses the switch, and held takes the ball, R or start begins
// again, Escape quits.

#include "dream/asset_source/asset_source.h"
#include "dream/core/asset_database.h"
#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/follow_camera.h"
#include "dream/runtime/game.h"
#include "dream/runtime/interactions.h"
#include "dream/runtime/level.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "dream/runtime/world_memory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>

using namespace dream;
using core::Vec3;

namespace {

constexpr float k_step = 1.0f / 120.0f;
constexpr float k_walk_speed = 2.2f;
constexpr float k_run_speed = 4.5f;
// How near the hero must be for a door to open, how far it slides and how quickly.
constexpr float k_door_reach = 2.2f;
constexpr float k_door_width = 2.0f;
constexpr float k_door_speed = 2.5f;

struct Door {
    const char* entity;
    // The areas on its sides.
    const char* before;
    const char* behind;
    runtime::Entity id = runtime::k_no_entity;
};

class Places final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Before the scenes load, so their "rigid_body" and "character" components are known.
        if (auto ready = m_physics.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_camera.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_memory.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interactions.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_level.initialize(app); !ready.has_value()) {
            return ready;
        }
        m_level.remember_in(&m_memory);
        m_renderer.set_sight(&m_level.sight());
        m_on_loaded = app.events().subscribe<runtime::AreaLoaded>(
            [this](const runtime::AreaLoaded& loaded) { light_lamp(loaded.area); });
        m_on_interacted = app.events().subscribe<runtime::Interacted>(
            [this](const runtime::Interacted& used) { use(used); });
        const auto walls = m_physics.layers({"level"});
        if (!walls.has_value()) {
            return walls.error();
        }
        m_camera.set_obstacle_layers(walls.value());
        m_interactions.stop_at_walls(&m_physics, walls.value());

        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        if (auto begun = begin(app); !begun.has_value()) {
            return begun;
        }
        // Checks compare a picture: the hero walks for a while, the same every run, and holds
        // there.
        if (const auto time = app.config().get_float("demo.time")) {
            follow_script(app, static_cast<float>(*time));
            m_held = true;
        } else {
            app.set_mouse_captured(true);
        }
        return {};
    }

    void on_fixed_update(runtime::App& /*app*/, double step_seconds) override {
        if (!m_held) {
            step(static_cast<float>(step_seconds));
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const runtime::InputActions& input = app.input();
        if (input.was_pressed("restart")) {
            if (auto begun = begin(app); !begun.has_value()) {
                DREAM_LOG_ERROR("{}", begun.error().message);
            }
        }
        if (!m_held) {
            const auto seconds = static_cast<float>(time.delta_seconds);
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            m_walk = m_camera.walk(app) * (input.is_down("run") ? k_run_speed : k_walk_speed);
            m_camera.update(app, seconds);
            turn_hero(seconds);
            m_level.update(hero_position(), seconds);
        }
        m_world->update_transforms();
        if (!m_held) {
            m_interactions.update(
                *m_world,
                {.position = hero_position() + Vec3{0.0f, 1.2f, 0.0f}, .forward = look_way()},
                m_hero, input.is_down("use"), static_cast<float>(time.delta_seconds));
            mark(m_interactions.current());
        }
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.35f, 0.42f, 0.52f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        std::string loaded;
        std::string seen;
        for (const level_streaming::Area& area : m_level.areas()) {
            if (m_level.is_ready(area.name)) {
                loaded += (loaded.empty() ? "" : ",") + area.name;
            }
            if (m_level.sight().sees_place(*m_level.find(area.name))) {
                seen += (seen.empty() ? "" : ",") + area.name;
            }
        }
        const auto here = m_level.area_at(hero_position());
        const std::string report =
            std::format("frames={} area={} loaded={} seen={} entities={}", m_frames,
                        here.has_value() ? m_level.areas()[*here].name : "none", loaded, seen,
                        m_world->registry().view<runtime::InArea>().size());
        m_level.close();
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    core::Result<void> begin(runtime::App& app) {
        // Of a scene that is no area's, the game opens the bundle.
        if (app.asset_source() != nullptr) {
            const auto mounted =
                app.asset_source()->mount(app.asset_database().bundle_of("scenes/base.toml"));
            if (!mounted.has_value()) {
                return mounted;
            }
        }
        auto world = app.scenes().load("assets:/scenes/base.toml");
        if (!world.has_value()) {
            return world.error();
        }
        // The level, the camera and the physics leave the old world before it goes. What the level
        // remembers of it as it closes goes too.
        m_level.close();
        m_memory.clear();
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        m_world = std::move(world).value();
        m_hero = m_world->find("hero");
        m_marked = runtime::k_no_entity;
        for (Door& door : m_doors) {
            door.id = m_world->find(door.entity);
        }
        if (auto opened = m_level.open("assets:/levels/house.toml", *m_world);
            !opened.has_value()) {
            return opened;
        }
        // The first rooms must be there before the hero is.
        m_level.update(hero_position(), 0.0f);
        m_level.finish_loading();
        m_world->update_transforms();
        m_physics.attach(m_world.get());
        m_camera.attach(m_world.get(), &m_physics);
        m_camera.follow(m_hero);
        m_walk = {};
        return {};
    }

    void step(float seconds) {
        runtime::Registry& registry = m_world->registry();
        const Vec3 hero = hero_position();
        for (const Door& door : m_doors) {
            Vec3& position = registry.get<runtime::Transform>(door.id).position;
            const bool open = std::abs(hero.z - position.z) < k_door_reach &&
                              std::abs(hero.x) < k_door_reach && m_level.is_ready(door.before) &&
                              m_level.is_ready(door.behind);
            // Aside, into the wall.
            const float way = (open ? k_door_speed : -k_door_speed) * seconds;
            position.x = std::clamp(position.x + way, 0.0f, k_door_width);
            m_level.set_open(door.entity, position.x > 0.0f);
        }
        registry.get<runtime::Character3D>(m_hero).walk = m_walk;
        m_physics.step(seconds);
    }

    void use(const runtime::Interacted& used) {
        if (used.action == "take") {
            // The level notes that it is gone.
            m_world->destroy_entity(used.entity);
        } else if (used.action == "switch") {
            m_memory.set(*m_world, used.entity, "off",
                         !m_memory.is_set(*m_world, used.entity, "off"));
            light_lamp(m_world->registry().get<runtime::InArea>(used.entity).area);
        }
    }

    // As the area's switch says, if it has one.
    void light_lamp(std::uint32_t area) {
        runtime::Registry& registry = m_world->registry();
        for (const auto [entity, in, thing] :
             registry.view<const runtime::InArea, const runtime::Interactable>().each()) {
            if (in.area != area || thing.action != "switch") {
                continue;
            }
            const float intensity = m_memory.is_set(*m_world, entity, "off") ? 0.0f : 6.0f;
            for (const auto [lamp, lamp_in, light] :
                 registry.view<const runtime::InArea, runtime::PointLight>().each()) {
                if (lamp_in.area == area) {
                    light.intensity = intensity;
                }
            }
        }
    }

    // Brightens what the hero would use.
    void mark(runtime::Entity entity) {
        runtime::Registry& registry = m_world->registry();
        if (entity == m_marked) {
            return;
        }
        if (registry.valid(m_marked)) {
            registry.get<runtime::MeshRenderer>(m_marked).tint = m_marked_tint;
        }
        m_marked = entity;
        if (entity != runtime::k_no_entity) {
            core::Vec4& tint = registry.get<runtime::MeshRenderer>(entity).tint;
            m_marked_tint = tint;
            tint = core::Vec4{tint.x * 2.0f, tint.y * 2.0f, tint.z * 2.0f, tint.w};
        }
    }

    void turn_hero(float seconds) {
        if (core::length(m_walk) < 0.05f) {
            return;
        }
        core::Quat& rotation = m_world->registry().get<runtime::Transform>(m_hero).rotation;
        const float yaw = std::atan2(-m_walk.x, -m_walk.z);
        rotation = core::slerp(rotation, camera_rig::look_rotation(yaw, 0.0f),
                               1.0f - std::exp(-seconds * 12.0f));
    }

    // Through the first door and up to the second, which shows the store.
    void follow_script(const runtime::App& app, float seconds) {
        for (float at = 0.0f; at < seconds; at += k_step) {
            m_walk = hero_position().z > -6.0f ? Vec3{0.0f, 0.0f, -k_run_speed} : Vec3{};
            step(k_step);
            m_physics.update_transforms(1.0f);
            m_camera.update(app, k_step);
            turn_hero(k_step);
            m_level.update(hero_position(), k_step);
            m_level.finish_loading();
        }
    }

    // Where the camera looks.
    [[nodiscard]] Vec3 look_way() const {
        const runtime::Entity camera = runtime::active_camera(*m_world);
        return core::normalized(core::transform_direction(
            m_world->registry().get<runtime::WorldTransform>(camera).matrix,
            Vec3{0.0f, 0.0f, -1.0f}));
    }

    [[nodiscard]] Vec3 hero_position() const {
        return m_world->registry().get<runtime::Transform>(m_hero).position;
    }

    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::FollowCamera m_camera;
    std::unique_ptr<runtime::World> m_world;
    runtime::WorldMemory m_memory;
    runtime::Interactions m_interactions;
    // After the world, whose entities it holds, and what remembers them.
    runtime::Level m_level;
    runtime::Subscription m_on_loaded;
    runtime::Subscription m_on_interacted;
    runtime::Entity m_marked = runtime::k_no_entity;
    core::Vec4 m_marked_tint;
    runtime::Entity m_hero = runtime::k_no_entity;
    std::array<Door, 3> m_doors{Door{"door_0", "hall", "corridor"},
                                Door{"door_1", "corridor", "store"},
                                Door{"door_2", "store", "yard"}};
    Vec3 m_walk;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Places>();
}
