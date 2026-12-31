// Acoustics (docs/guides/sound.md): a radio plays in a small room, behind a door that muffles it
// while it is closed. A clock ticks in a large hall that echoes, as do the hero's steps in there.
//
// Controls: WASD or the left stick walk, the mouse or the right stick look, Shift or the left
// shoulder runs. E or south opens and closes the door. F or north shows the rooms, and where each
// sound seems to come from. M or west has music play instead of the radio, louder at a run. Q or
// the right shoulder muffles all of the world, as if under water. R or start begins again, Escape
// quits.

#include "dream/runtime/acoustics.h"
#include "dream/core/log.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/follow_camera.h"
#include "dream/runtime/game.h"
#include "dream/runtime/music.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <utility>

using namespace dream;
using core::Vec3;

namespace {

constexpr float k_step = 1.0f / 60.0f;
constexpr float k_walk_speed = 1.5f;
constexpr float k_run_speed = 2.8f;
// How fast the "walk" clip goes over the ground.
constexpr float k_clip_speed = 1.2f;
constexpr float k_stride = 0.8f;
constexpr float k_door_height = 1.0f;
constexpr float k_door_way = 2.05f;
constexpr const char* k_score = "assets:/music/house.music.toml";

class HouseOfSounds final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        // All before the scene loads, so their components are known.
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_physics.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_audio.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_acoustics.initialize(app, m_audio); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_music.initialize(app, m_audio); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_music.load(k_score); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_camera.initialize(app); !ready.has_value()) {
            return ready;
        }
        const auto level = m_physics.layers({"level"});
        if (!level.has_value()) {
            return level.error();
        }
        m_camera.set_obstacle_layers(level.value());
        m_acoustics.stop_at_walls(&m_physics, level.value());
        m_group = m_audio.group("world");
        for (auto [sound, path] : {std::pair{&m_step_sound, "assets:/sounds/step.wav"},
                                   std::pair{&m_tick_sound, "assets:/sounds/click.wav"},
                                   std::pair{&m_door_sound, "assets:/sounds/throw.wav"}}) {
            auto loaded = app.assets().load<runtime::SoundAsset>(path);
            if (!loaded.has_value()) {
                return loaded.error();
            }
            *sound = std::move(loaded).value();
        }

        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        if (auto loaded = load_scene(app); !loaded.has_value()) {
            return loaded;
        }
        // Checks compare a picture: the hero goes a set way, the same every run, and holds there.
        if (const auto time = app.config().get_float("demo.time")) {
            m_held = true;
            m_show = true;
            follow_script(static_cast<float>(*time));
        } else {
            app.set_mouse_captured(true);
        }
        return {};
    }

    void on_fixed_update(runtime::App& /*app*/, double step_seconds) override {
        if (!m_held) {
            m_physics.step(static_cast<float>(step_seconds));
        }
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const runtime::InputActions& input = app.input();
        if (input.was_pressed("restart")) {
            if (auto loaded = load_scene(app); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
            }
        }
        if (input.was_pressed("show")) {
            m_show = !m_show;
        }
        if (!m_held) {
            m_physics.update_transforms(static_cast<float>(app.fixed_step_alpha()));
            const float seconds = static_cast<float>(time.delta_seconds);
            if (input.was_pressed("music")) {
                play_music(!m_plays);
            }
            if (input.was_pressed("muffle")) {
                m_muffled = !m_muffled;
                m_audio.set_group_effect(
                    m_group, m_muffled ? audio::Effect{.volume = 0.7f, .low_pass = 350.0f}
                                       : audio::Effect{});
            }
            const bool run = input.is_down("run");
            update(m_camera.walk(app) * (run ? k_run_speed : k_walk_speed),
                   input.was_pressed("use"), seconds);
            m_camera.update(app, seconds);
        }
        m_world->update_transforms();
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        if (m_show) {
            m_acoustics.debug_draw(*m_world, m_renderer.debug_lines());
        }
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.6f, 0.72f, 0.86f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format("frames={} steps={} door={:.2f} music=[{}]",
                                               m_frames, m_steps, opened(), m_music.describe());
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    core::Result<void> load_scene(runtime::App& app) {
        auto world = app.scenes().load("assets:/scenes/house.toml");
        if (!world.has_value()) {
            return world.error();
        }
        // The camera and the physics leave the old world before it goes, and what it played stops,
        // the music with it: the new one starts with the radio.
        m_camera.attach(nullptr, nullptr);
        m_physics.attach(nullptr);
        m_audio.update(nullptr);
        m_music.stop(0.0f);
        m_plays = false;
        m_world = std::move(world).value();
        m_hero = m_world->find("hero");
        m_body = m_world->find("hero_body");
        m_door = m_world->find("door");
        m_open = false;
        m_walked = 0.0f;
        m_until_tick = 0.0f;
        m_physics.attach(m_world.get());
        m_camera.attach(m_world.get(), &m_physics);
        m_camera.rig()->set_view(camera_rig::View::Orbit);
        m_camera.follow(m_hero);
        return {};
    }

    void update(Vec3 walk, bool use, float seconds) {
        runtime::Registry& registry = m_world->registry();
        auto& hero = registry.get<runtime::Character3D>(m_hero);
        hero.walk = walk;
        const Vec3 at = registry.get<runtime::Transform>(m_hero).position;
        turn_hero(walk, seconds);

        const float speed = core::length(Vec3{hero.velocity.x, 0.0f, hero.velocity.z});
        m_walked += speed * seconds;
        if (m_walked >= k_stride) {
            m_walked = 0.0f;
            ++m_steps;
            play(m_step_sound, at, speed > 2.0f ? 0.8f : 0.45f);
        }
        m_until_tick -= seconds;
        if (m_until_tick <= 0.0f) {
            m_until_tick += 1.0f;
            const Entity clock = m_world->find("clock");
            play(m_tick_sound, registry.get<runtime::Transform>(clock).position, 1.0f);
        }
        move_door(use, seconds);

        auto& graph = registry.get<runtime::AnimatorGraph>(m_body);
        graph.set("speed", speed);
        graph.set("pace", std::max(speed / k_clip_speed, 1.0f));
        m_animation.update(*m_world, seconds);
        m_world->update_transforms();

        m_music.set("hurry", speed > 2.0f ? 1.0f : 0.0f);
        m_music.update(seconds);
        m_audio.update(m_world.get(), seconds);
    }

    using Entity = runtime::Entity;

    void play(const runtime::AssetRef<runtime::SoundAsset>& sound, Vec3 at, float volume) {
        // Checks have only the radio, as how long a short sound plays depends on the computer.
        if (!m_held) {
            m_audio.play_at(
                sound, at,
                {.volume = volume, .min_distance = 2.0f, .max_distance = 40.0f, .group = m_group});
        }
    }

    // In place of the radio, as the engine's only tune is on both.
    void play_music(bool plays) {
        m_plays = plays;
        if (plays) {
            // Leads into "quiet" by itself.
            m_music.play(k_score, "found");
        } else {
            m_music.stop(1.0f);
        }
        m_audio.device()->fade(m_audio.source_voice(m_world->find("radio")), plays ? 0.0f : 1.0f,
                               1.0f);
    }

    [[nodiscard]] float opened() const {
        const float height = m_world->registry().get<runtime::Transform>(m_door).position.y;
        return (height - k_door_height) / k_door_way;
    }

    // Up into the wall when it opens. What is heard through it follows.
    void move_door(bool use, float seconds) {
        runtime::Registry& registry = m_world->registry();
        Vec3& door = registry.get<runtime::Transform>(m_door).position;
        const Vec3 hero = registry.get<runtime::Transform>(m_hero).position;
        if (use && core::length(Vec3{door.x - hero.x, 0.0f, door.z - hero.z}) < 2.6f) {
            m_open = !m_open;
            play(m_door_sound, door, 0.8f);
        }
        const float aim = m_open ? k_door_height + k_door_way : k_door_height;
        door.y += std::clamp(aim - door.y, -2.0f * seconds, 2.0f * seconds);
        registry.get<runtime::SoundOpening>(m_world->find("doorway")).open =
            std::clamp(opened(), 0.0f, 1.0f);
    }

    void turn_hero(Vec3 walk, float seconds) {
        if (core::length(walk) < 0.05f) {
            return;
        }
        core::Quat& rotation = m_world->registry().get<runtime::Transform>(m_hero).rotation;
        rotation =
            core::slerp(rotation, camera_rig::look_rotation(std::atan2(-walk.x, -walk.z), 0.0f),
                        1.0f - std::exp(-seconds * 12.0f));
    }

    // Opens the door from the corridor, and stands a little to its side: the radio is heard from
    // the doorway. Seen from the scene's own camera, above the house.
    void follow_script(float seconds) {
        const int steps = static_cast<int>(std::lround(seconds / k_step));
        for (int i = 0; i < steps; ++i) {
            m_physics.step(k_step);
            m_physics.update_transforms(1.0f);
            const bool walks = i < 60;
            update(walks ? Vec3{0.3f, 0.0f, 1.0f} : Vec3{}, i == 10, k_step);
        }
    }

    runtime::Renderer m_renderer;
    runtime::Physics3D m_physics;
    runtime::Animation m_animation;
    runtime::Audio m_audio;
    runtime::Acoustics m_acoustics;
    runtime::Music m_music;
    runtime::FollowCamera m_camera;
    std::unique_ptr<runtime::World> m_world;
    runtime::AssetRef<runtime::SoundAsset> m_step_sound;
    runtime::AssetRef<runtime::SoundAsset> m_tick_sound;
    runtime::AssetRef<runtime::SoundAsset> m_door_sound;
    audio::GroupHandle m_group;
    Entity m_hero = runtime::k_no_entity;
    Entity m_body = runtime::k_no_entity;
    Entity m_door = runtime::k_no_entity;
    float m_walked = 0.0f;
    float m_until_tick = 0.0f;
    int m_steps = 0;
    bool m_open = false;
    bool m_plays = false;
    bool m_muffled = false;
    bool m_held = false;
    bool m_show = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<HouseOfSounds>();
}
