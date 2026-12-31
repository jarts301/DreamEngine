// Compute (docs/guides/compute.md): a compute shader fills a grid of cells with colors in a storage
// buffer each frame, and a draw over the window reads them back, through the graphics interface
// alone (ADR 0064). The colors drift with time; space stops them, and escape quits.
//
// The picture is the same on every graphics backend, which the checks compare with one reference,
// so a dispatch that didn't run, wrote the wrong cells, or wasn't finished before the draw shows.

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

using namespace dream;

namespace {

struct ScreenVertex {
    float position[2];
    float uv[2];
};

// Covers the window, with texture coordinates from the top left.
constexpr std::array<ScreenVertex, 3> k_screen{{
    {{-1.0f, -1.0f}, {0.0f, 1.0f}},
    {{3.0f, -1.0f}, {2.0f, 1.0f}},
    {{-1.0f, 3.0f}, {0.0f, -1.0f}},
}};

// cells_compute.slang and cells.slang read the same block.
struct Uniforms {
    float columns = 0.0f;
    float rows = 0.0f;
    float time = 0.0f;
    float unused = 0.0f;
};

constexpr std::uint32_t k_columns = 32;
constexpr std::uint32_t k_rows = 18;
constexpr std::uint32_t k_cells = k_columns * k_rows;
// cells_compute.slang's threads in a group.
constexpr std::uint32_t k_group_size = 64;

class ComputeGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        rhi::Device* const device = app.device();
        if (device == nullptr) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "This game needs a graphics module"};
        }
        if (!device->supports_compute()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "This game needs a graphics device that runs compute shaders"};
        }
        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // Checks compare a picture, so they hold the colors at one moment.
        if (const std::optional<double> held = config.get_float("demo.time")) {
            m_time = *held;
            m_moving = false;
        }

        core::Result<rhi::ShaderHandle> fill =
            load_shader(app, *device, "cells_compute.comp", rhi::ShaderStage::Compute);
        core::Result<rhi::ShaderHandle> vertex =
            load_shader(app, *device, "cells.vert", rhi::ShaderStage::Vertex);
        core::Result<rhi::ShaderHandle> fragment =
            load_shader(app, *device, "cells.frag", rhi::ShaderStage::Fragment);
        for (const auto* loaded : {&fill, &vertex, &fragment}) {
            if (!loaded->has_value()) {
                return loaded->error();
            }
        }
        m_shaders = {fill.value(), vertex.value(), fragment.value()};

        core::Result<rhi::PipelineHandle> fill_pipeline =
            device->create_compute_pipeline(fill.value());
        if (!fill_pipeline.has_value()) {
            return fill_pipeline.error();
        }
        m_fill = fill_pipeline.value();

        constexpr std::array attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ScreenVertex, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(ScreenVertex, uv)},
        };
        core::Result<rhi::PipelineHandle> draw = device->create_pipeline(rhi::PipelineDesc{
            .vertex_shader = vertex.value(),
            .fragment_shader = fragment.value(),
            .vertex_stride = sizeof(ScreenVertex),
            .attributes = attributes,
            .depth_test = false,
            .cull = rhi::CullMode::None,
        });
        if (!draw.has_value()) {
            return draw.error();
        }
        m_draw = draw.value();

        // Starts dark: what the compute shader doesn't write stays so.
        const std::vector<std::byte> empty(std::size_t{k_cells} * rhi::k_storage_element_size);
        core::Result<rhi::BufferHandle> cells =
            device->create_buffer(rhi::BufferUsage::Storage, empty);
        if (!cells.has_value()) {
            return cells.error();
        }
        m_cells = cells.value();
        DREAM_LOG_INFO("A grid of {}x{} cells, filled by a compute shader", k_columns, k_rows);
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        if (app.input().was_pressed("pause")) {
            m_moving = !m_moving;
        }
        if (m_moving) {
            m_time += time.delta_seconds;
        }
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& /*app*/, rhi::CommandList& commands) override {
        const Uniforms uniforms{static_cast<float>(k_columns), static_cast<float>(k_rows),
                                static_cast<float>(m_time), 0.0f};
        const auto uniform_bytes = std::as_bytes(std::span(&uniforms, 1));

        // The cells, one thread each, before the pass that draws them.
        commands.set_uniforms(uniform_bytes);
        commands.bind_storage_buffer(0, m_cells);
        commands.dispatch(m_fill, {(k_cells + k_group_size - 1) / k_group_size, 1, 1});
        ++m_dispatches;

        commands.begin_render_pass(rhi::ClearColor{});
        commands.bind_pipeline(m_draw);
        commands.set_uniforms(uniform_bytes);
        commands.draw_vertices(std::as_bytes(std::span(k_screen)), 3);
        commands.end_render_pass();
    }

    void on_stop(runtime::App& app) override {
        if (rhi::Device* const device = app.device()) {
            device->destroy_pipeline(m_draw);
            device->destroy_pipeline(m_fill);
            device->destroy_buffer(m_cells);
            for (const rhi::ShaderHandle shader : m_shaders) {
                device->destroy_shader(shader);
            }
        }
        DREAM_LOG_INFO("frames={} dispatches={}", m_frames, m_dispatches);
    }

private:
    static core::Result<rhi::ShaderHandle> load_shader(runtime::App& app, rhi::Device& device,
                                                       std::string_view name,
                                                       rhi::ShaderStage stage) {
        const auto code = app.files().read(
            std::format("assets:/shaders/{}{}", name, device.shader_file_suffix()));
        if (!code.has_value()) {
            return code.error();
        }
        return device.create_shader(stage, code.value());
    }

    std::array<rhi::ShaderHandle, 3> m_shaders{};
    rhi::PipelineHandle m_fill;
    rhi::PipelineHandle m_draw;
    rhi::BufferHandle m_cells;
    double m_time = 0.0;
    bool m_moving = true;
    std::int64_t m_frames = 0;
    std::int64_t m_dispatches = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<ComputeGame>();
}
