// Texture streaming (docs/guides/texture-streaming.md): a hall of crates, brick walls, blocks and
// fences, whose textures are in memory only as sharp as the camera sees them. Walk down the hall,
// and the log tells what they take as it changes. The game only loads the scene and moves the
// camera: the settings are in dream.toml.
//
// Controls: walk with W and S, the up and down arrows, a gamepad's left stick or triggers, or by
// dragging up and down with a finger or the mouse. Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/streamed_textures.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>

using namespace dream;

namespace {

class Hall final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/hall.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera = runtime::active_camera(*m_world);
        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const runtime::InputActions& input = app.input();
        constexpr float k_speed = 6.0f; // Meters per second.
        float step =
            input.axis("back", "forward") * k_speed * static_cast<float>(time.delta_seconds);
        const float pointer = input.pointer_position().y;
        if (input.is_down("drag") && m_dragging) {
            step += (pointer - m_last_pointer) * 0.02f;
        }
        m_dragging = input.is_down("drag");
        m_last_pointer = pointer;
        core::Vec3& eye = m_world->registry().get<runtime::Transform>(m_camera).position;
        eye.z = std::clamp(eye.z - step, -50.0f, 6.0f);
        m_world->update_transforms();
        tell();
        if (input.was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format("frames={} draws={} streamed={}", m_frames,
                                               m_renderer.last_draw_count(), now().textures);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    [[nodiscard]] texture_streaming::Report now() const {
        const runtime::StreamedTextures* const streamed = m_renderer.streamed_textures();
        return streamed != nullptr ? streamed->report() : texture_streaming::Report{};
    }

    void tell() {
        const texture_streaming::Report report = now();
        if (report.loading == 0 && report.bytes != m_told) {
            m_told = report.bytes;
            DREAM_LOG_INFO("{} textures take {} KB; as sharp as the view needs, {} KB",
                           report.textures, report.bytes / 1024, report.wanted_bytes / 1024);
        }
    }

    runtime::Renderer m_renderer;
    std::unique_ptr<runtime::World> m_world;
    runtime::Entity m_camera = runtime::k_no_entity;
    float m_last_pointer = 0.0f;
    bool m_dragging = false;
    std::uint64_t m_told = 0;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Hall>();
}
