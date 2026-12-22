// Material shaders (docs/guides/material-shaders.md): the game's own looks for its models'
// materials, in shaders/, chosen by assets/models/*.materials.toml. The leaves, the light around
// the walker and the water need no code at all: the game only says how far each crate has
// dissolved.
//
// Controls: turn and zoom with A/D and W/S, the arrows, a gamepad's left stick and triggers, or by
// dragging with a finger or the mouse. Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <vector>

using namespace dream;

namespace {

class MaterialShaders final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Before the scene loads, so its "animator" component is known.
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/material_shaders.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        for (const char* name : {"crate_0", "crate_1", "crate_2", "crate_3"}) {
            const runtime::Entity crate = m_world->find(name);
            if (crate == runtime::k_no_entity) {
                continue;
            }
            const auto& mesh = m_world->registry().get<runtime::MeshRenderer>(crate);
            m_crates.push_back(Crate{crate, mesh.entity_values.x});
        }
        m_quit_after_frames = app.config().get_int("demo.quit_after_frames").value_or(0);
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        m_camera.update(app, static_cast<float>(time.delta_seconds));
        m_animation.update(*m_world, time.delta_seconds);
        // Each comes and goes, starting as far along as its first number in the scene says.
        for (const Crate& crate : m_crates) {
            const auto phase = static_cast<float>(app.running_seconds() * 0.5) + crate.start * 3.0f;
            m_world->registry().get<runtime::MeshRenderer>(crate.entity).entity_values.x =
                0.4f - 0.4f * std::cos(phase);
        }
        m_world->update_transforms();
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} draws={}", m_frames, m_renderer.last_draw_count());
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    struct Crate {
        runtime::Entity entity;
        float start = 0.0f;
    };

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    std::vector<Crate> m_crates;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<MaterialShaders>();
}
