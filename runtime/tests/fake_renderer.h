#pragma once

#include "dream/renderer/scene_renderer.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::runtime::tests {

// One interface layer as the renderer was given it, with each command's texture looked up.
struct FakeUiLayer {
    core::Vec2 offset;
    bool premultiplied = false;
    std::vector<ui::DrawCommand> commands;
    std::vector<rhi::TextureHandle> textures;
};

// One batch of particles, copied.
struct FakeParticleBatch {
    std::vector<renderer::ParticleQuad> particles;
    rhi::TextureHandle texture;
    renderer::ParticleBlend blend = renderer::ParticleBlend::Alpha;
};

// One batch of trails, copied.
struct FakeTrailBatch {
    std::vector<renderer::TrailPoint> points;
    std::vector<std::uint32_t> lengths;
    renderer::ParticleBlend blend = renderer::ParticleBlend::Additive;
};

// One crowd, with its cells copied (ADR 0191).
struct FakeCrowd {
    renderer::Crowd crowd;
    std::vector<renderer::CrowdCell> cells;
};

// A copy of one frame, which only lives during render.
struct FakeFrame {
    platform::SurfaceSize size;
    rhi::ClearColor clear_color;
    std::optional<renderer::View> view;
    std::optional<renderer::Sunlight> sun;
    std::vector<renderer::MeshDraw> meshes;
    // Each mesh's shader_parameters, copied (ADR 0143).
    std::vector<std::vector<std::byte>> shader_parameters;
    float material_time = 0.0f;
    std::optional<renderer::Environment> environment;
    std::optional<renderer::Fog> fog;
    std::vector<renderer::FogPatch> fog_patches;
    std::optional<renderer::Wind> wind;
    std::vector<renderer::Light> lights;
    std::vector<renderer::Decal> decals;
    std::optional<renderer::ColorGrading> grading;
    std::vector<renderer::BakedLight> baked_light;
    std::vector<FakeCrowd> crowds;
    std::vector<renderer::WaterSurface> water;
    std::vector<FakeParticleBatch> particles;
    std::vector<FakeTrailBatch> trails;
    std::optional<core::Mat4> sprite_view;
    std::vector<std::vector<renderer::SpriteQuad>> sprites;
    std::vector<renderer::LineVertex> lines;
    std::vector<FakeUiLayer> ui_layers;
};

struct FakeRendererState {
    bool started = false;
    int shader_loads = 0;
    // Read through the reader load_shaders is given, and fails the load when missing.
    std::string shader_file = "assets:/shaders/fake_renderer.txt";
    std::vector<FakeFrame> frames;
    // Whether it draws presets differently, and each one it was given (ADR 0105).
    bool takes_quality = false;
    // Whether it uses an upscaler, and the one it was given (ADR 0167).
    bool takes_upscaler = false;
    upscaler::Upscaler* upscaler = nullptr;
    std::vector<renderer::Quality> qualities;
    // The material shaders it can load, by name, each load asked for, and each way of drawing one
    // it was told to prepare (ADR 0143).
    bool draws_material_shaders = true;
    std::map<std::string, renderer::MaterialShaderInfo, std::less<>> material_shaders;
    std::vector<std::string> material_loads;
    std::vector<renderer::MaterialShaderUse> material_uses;
    // Whether it draws the light of rooms, those it was given, whose numbers are their places from
    // 1, and the numbers it was told to let go of (ADR 0187).
    bool draws_baked_light = false;
    std::vector<renderer::BakedRoom> rooms;
    std::vector<renderer::BakedRoomId> unloaded_rooms;
    // Whether it draws crowds and water (ADR 0191, 0193).
    bool draws_crowds = false;
    bool draws_water = false;
    // Whether it draws clusters (ADR 0194), and how often it was asked to.
    bool takes_clusters = false;
    int cluster_requests = 0;
};

// A renderer module that records what the runtime gives it, and only clears the window.
class FakeRenderer final : public renderer::SceneRenderer {
public:
    explicit FakeRenderer(FakeRendererState& state) : m_state(state) {}

    core::Result<void> start(rhi::Device&) override {
        m_state.started = true;
        return {};
    }

    core::Result<void> load_shaders(const renderer::FileReader& read_file) override {
        const auto file = read_file(m_state.shader_file);
        if (!file.has_value()) {
            return file.error();
        }
        ++m_state.shader_loads;
        return {};
    }

    bool set_quality(const renderer::Quality& quality) override {
        m_state.qualities.push_back(quality);
        return m_state.takes_quality;
    }

    bool set_upscaler(upscaler::Upscaler& upscaler) override {
        m_state.upscaler = &upscaler;
        return m_state.takes_upscaler;
    }

    bool use_clusters() override {
        ++m_state.cluster_requests;
        return m_state.takes_clusters;
    }

    bool draws_crowds() const override {
        return m_state.draws_crowds;
    }

    bool draws_water() const override {
        return m_state.draws_water;
    }

    bool draws_baked_light() const override {
        return m_state.draws_baked_light;
    }

    core::Result<renderer::BakedRoomId> load_baked_light(renderer::BakedRoom room) override {
        // Only its shape, as a real one lets go of the rest once the graphics card has it.
        room.texels = nullptr;
        m_state.rooms.push_back(std::move(room));
        return static_cast<renderer::BakedRoomId>(m_state.rooms.size());
    }

    void unload_baked_light(renderer::BakedRoomId room) override {
        m_state.unloaded_rooms.push_back(room);
    }

    bool draws_material_shaders() const override {
        return m_state.draws_material_shaders;
    }

    core::Result<renderer::MaterialShaderInfo>
    load_material_shader(std::string_view name, const renderer::FileReader&) override {
        m_state.material_loads.emplace_back(name);
        const auto found = m_state.material_shaders.find(name);
        if (found == m_state.material_shaders.end()) {
            return core::Error{core::ErrorCode::NotFound, "no such material shader"};
        }
        return found->second;
    }

    core::Result<void> prepare_material_shader(renderer::MaterialShaderId,
                                               const renderer::MaterialShaderUse& use) override {
        m_state.material_uses.push_back(use);
        return {};
    }

    renderer::FrameStats render(rhi::CommandList& commands,
                                const renderer::Frame& frame) override {
        FakeFrame copy{.size = frame.size,
                       .clear_color = frame.clear_color,
                       .view = frame.view,
                       .sun = frame.sun,
                       .meshes = {frame.meshes.begin(), frame.meshes.end()},
                       .shader_parameters = {},
                       .material_time = frame.material_time,
                       .environment = frame.environment,
                       .fog = frame.fog,
                       .fog_patches = {frame.fog_patches.begin(), frame.fog_patches.end()},
                       .wind = frame.wind,
                       .lights = {frame.lights.begin(), frame.lights.end()},
                       .decals = {frame.decals.begin(), frame.decals.end()},
                       .grading = frame.grading,
                       .baked_light = {frame.baked_light.begin(), frame.baked_light.end()},
                       .crowds = {},
                       .water = {frame.water.begin(), frame.water.end()},
                       .particles = {},
                       .sprite_view = frame.sprite_view,
                       .sprites = {},
                       .lines = {frame.lines.begin(), frame.lines.end()},
                       .ui_layers = {}};
        for (const renderer::MeshDraw& mesh : frame.meshes) {
            copy.shader_parameters.emplace_back(mesh.shader_parameters.begin(),
                                                mesh.shader_parameters.end());
        }
        for (const renderer::Crowd& crowd : frame.crowds) {
            copy.crowds.push_back({crowd, {crowd.cells.begin(), crowd.cells.end()}});
        }
        for (const renderer::ParticleBatch& batch : frame.particles) {
            copy.particles.push_back(
                FakeParticleBatch{.particles = {batch.particles.begin(), batch.particles.end()},
                                  .texture = batch.texture,
                                  .blend = batch.blend});
        }
        for (const renderer::TrailBatch& batch : frame.trails) {
            copy.trails.push_back(
                FakeTrailBatch{.points = {batch.points.begin(), batch.points.end()},
                               .lengths = {batch.lengths.begin(), batch.lengths.end()},
                               .blend = batch.blend});
        }
        for (const renderer::SpriteBatch& batch : frame.sprites) {
            copy.sprites.emplace_back(batch.sprites.begin(), batch.sprites.end());
        }
        renderer::FrameStats stats;
        stats.draws = static_cast<std::uint32_t>(frame.meshes.size());
        stats.lines = static_cast<std::uint32_t>(frame.lines.size() / 2);
        if (frame.sun.has_value() && frame.sun->casts_shadows) {
            for (const renderer::MeshDraw& mesh : frame.meshes) {
                stats.shadow_casters += mesh.casts_shadows ? 1 : 0;
            }
        }
        for (const renderer::UiLayer& layer : frame.ui_layers) {
            FakeUiLayer& recorded = copy.ui_layers.emplace_back();
            recorded.offset = layer.offset;
            if (layer.list == nullptr) {
                continue;
            }
            recorded.premultiplied = layer.list->premultiplied_alpha;
            recorded.commands = layer.list->commands;
            for (const ui::DrawCommand& command : layer.list->commands) {
                recorded.textures.push_back(frame.ui_texture(command.texture));
            }
            stats.ui_commands += static_cast<std::uint32_t>(layer.list->commands.size());
        }
        m_state.frames.push_back(std::move(copy));

        commands.begin_render_pass(frame.clear_color);
        commands.end_render_pass();
        return stats;
    }

    std::string_view describe() const override {
        return "The fake renderer records frames";
    }

private:
    FakeRendererState& m_state;
};

} // namespace dream::runtime::tests
