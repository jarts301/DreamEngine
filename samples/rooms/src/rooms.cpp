// Light for rooms, worked out beforehand (docs/guides/baked-light.md): the sun comes into a hall
// through its window, and a lamp stands behind a screen in the den behind it. The light that goes
// on from there, from wall to wall and around corners, was baked into the files of assets/light,
// with a picture of each room for smooth things to mirror. A crate goes from one room to the other
// and is lit by both. The floor mirrors what is on the screen. Only the 'forward_hd' renderer draws
// either.
//
// Controls: W, A, S and D, or a gamepad's left stick, walk; the arrows, its right stick, or
// dragging look around. 1, or west, turns the baked light off and on; 2, or north, the reflections
// of the screen; Space, or south, stops the crate. B bakes the light again, which takes some
// seconds, and writes it to the folder that the program was started with, if any. Escape quits.
//
// Started with `--bake <folder>`, it bakes the light, writes it there and quits.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/light_baking.h"
#include "dream/runtime/program.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/skies.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>

using namespace dream;
using core::Vec3;

namespace {

// Where one can stand: the hall, the den and the way between them, from above.
struct Area {
    float left, right, back, front;
};
constexpr std::array k_areas{Area{-5.6f, 1.6f, -3.6f, 3.6f}, Area{2.7f, 7.9f, -2.6f, 2.6f},
                             Area{1.6f, 2.7f, -0.6f, 0.6f}};
constexpr float k_walk = 2.5f; // Meters a second.
constexpr float k_turn = 1.6f; // Radians a second.

// The nearest place to stand to (x, z).
Vec3 kept_inside(Vec3 place) {
    Vec3 best = place;
    float nearest = 1e9f;
    for (const Area& area : k_areas) {
        const Vec3 at{std::clamp(place.x, area.left, area.right), place.y,
                      std::clamp(place.z, area.back, area.front)};
        const float away = core::length(at - place);
        if (away < nearest) {
            nearest = away;
            best = at;
        }
    }
    return best;
}

class RoomsSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_skies.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_baking.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/rooms.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera = m_world->find("camera");
        m_crate = m_world->find("crate");
        runtime::Registry& registry = m_world->registry();
        const Vec3 way = registry.get<runtime::Camera>(m_camera).target.value_or(Vec3{}) -
                         registry.get<runtime::Transform>(m_camera).position;
        m_yaw = std::atan2(way.x, -way.z);
        m_pitch = std::asin(way.y / core::length(way));

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        m_step = config.get_float("demo.step");

        const auto arguments = runtime::program_arguments();
        if (arguments.size() == 2 && arguments[0] == "--bake") {
            m_folder = arguments[1];
            m_only_bake = true;
            m_skies.update(*m_world);
            m_world->update_transforms();
            return m_baking.start(*m_world);
        }
        if (arguments.size() == 1) {
            m_folder = arguments[0];
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const float seconds = static_cast<float>(m_step.value_or(time.delta_seconds));
        if (app.input().was_pressed("baked")) {
            show_baked(!m_baked);
        }
        if (app.input().was_pressed("reflections")) {
            m_quality.screen_reflections = !m_quality.screen_reflections;
            m_renderer.backend()->set_quality(m_quality);
            DREAM_LOG_INFO("Reflections of the screen: {}",
                           m_quality.screen_reflections ? "on" : "off");
        }
        if (app.input().was_pressed("pause")) {
            m_paused = !m_paused;
        }
        walk(app, seconds);
        move_crate(m_paused ? 0.0f : seconds);
        m_skies.update(*m_world);
        m_world->update_transforms();
        bake(app);
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames && !m_only_bake)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format(
            "frames={} draws={} rooms={} baked={}", m_frames, m_renderer.last_draw_count(),
            m_renderer.last_baked_room_count(), m_baked ? "on" : "off");
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    void walk(runtime::App& app, float seconds) {
        const runtime::InputActions& input = app.input();
        float across = input.axis("turn_left", "turn_right") * k_turn * seconds;
        float up = input.axis("look_down", "look_up") * k_turn * seconds;
        if (input.is_down("drag")) {
            const auto at = input.pointer_position();
            const core::Vec2 pointer{at.x, at.y};
            if (m_dragged_to.has_value()) {
                across -= (pointer.x - m_dragged_to->x) * 0.004f;
                up += (pointer.y - m_dragged_to->y) * 0.004f;
            }
            m_dragged_to = pointer;
        } else {
            m_dragged_to.reset();
        }
        m_yaw += across;
        m_pitch = std::clamp(m_pitch + up, -1.4f, 1.4f);

        const Vec3 ahead{std::sin(m_yaw), 0.0f, -std::cos(m_yaw)};
        const Vec3 aside{std::cos(m_yaw), 0.0f, std::sin(m_yaw)};
        runtime::Registry& registry = m_world->registry();
        Vec3& position = registry.get<runtime::Transform>(m_camera).position;
        position = kept_inside(position + (ahead * input.axis("back", "forward") +
                                           aside * input.axis("left", "right")) *
                                              (k_walk * seconds));
        registry.get<runtime::Camera>(m_camera).target =
            position + ahead * std::cos(m_pitch) + Vec3{0.0f, std::sin(m_pitch), 0.0f};
    }

    // From the hall through the door to the den and back.
    void move_crate(float seconds) {
        m_seconds += seconds;
        const float share = 0.5f - 0.5f * std::cos(static_cast<float>(m_seconds) * 0.4f);
        runtime::Transform& crate = m_world->registry().get<runtime::Transform>(m_crate);
        crate.position.x = core::lerp(0.4f, 4.2f, share);
        crate.rotation = core::quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f},
                                                    0.5f + static_cast<float>(m_seconds) * 0.5f);
    }

    void show_baked(bool on) {
        m_baked = on;
        // Without them, the sky's light comes through the walls, as in games without baked light.
        for (const auto [entity, light] : m_world->registry().view<runtime::BakedLight>().each()) {
            if (on) {
                light.map = m_maps[light.file];
            } else {
                m_maps[light.file] = light.map;
                light.map = {};
            }
        }
        DREAM_LOG_INFO("Baked light: {}", on ? "on" : "off");
    }

    void bake(runtime::App& app) {
        if (app.input().was_pressed("bake") && !m_baking.busy()) {
            if (const auto started = m_baking.start(*m_world); !started.has_value()) {
                DREAM_LOG_ERROR("Can't bake: {}", started.error().message);
                return;
            }
            DREAM_LOG_INFO("Baking the light");
        }
        if (m_only_bake) {
            m_baking.wait();
        }
        if (m_baking.update(*m_world)) {
            m_baked = true;
            DREAM_LOG_INFO("Baked the light of {} rooms", m_baking.made().size());
            if (!m_folder.empty()) {
                if (const auto saved = m_baking.save(m_folder); saved.has_value()) {
                    DREAM_LOG_INFO("Wrote it to {}", m_folder);
                } else {
                    DREAM_LOG_ERROR("{}", saved.error().message);
                }
            }
        }
        if (m_only_bake) {
            app.request_quit();
        }
    }

    runtime::Renderer m_renderer;
    runtime::Skies m_skies;
    runtime::LightBaking m_baking;
    std::unique_ptr<runtime::World> m_world;
    runtime::Entity m_camera = runtime::k_no_entity;
    runtime::Entity m_crate = runtime::k_no_entity;
    // The rooms' light while it is turned off.
    std::map<std::string, runtime::AssetRef<runtime::BakedLightAsset>> m_maps;
    renderer::Quality m_quality{};
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
    std::optional<core::Vec2> m_dragged_to;
    bool m_baked = true;
    bool m_paused = false;
    std::string m_folder;
    bool m_only_bake = false;
    double m_seconds = 0.0;
    std::optional<double> m_step;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<RoomsSample>();
}
