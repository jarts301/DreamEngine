#pragma once

#include "dream/rhi/rhi.h"

#include <algorithm>
#include <deque>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::renderer::tests {

// Records what the main loop asks of the graphics device. Lives outside the device, because the
// App takes ownership of it.
struct FakeDeviceState {
    std::vector<std::string> calls;
    int attach_failures_left = 0;
    bool frames_available = true;
    std::optional<core::Error> begin_frame_error;
    platform::NativeWindow last_window;
    std::vector<std::byte> last_uniforms;
    std::vector<std::byte> last_draw_uniforms;
    std::vector<std::byte> last_texture_update;
    std::vector<std::byte> last_vertices;
    std::vector<std::byte> last_instances;
    // Every bind_instances since the test last cleared it.
    std::vector<std::vector<std::byte>> instances;
    // What filters_depth_compares reports: true, as on most GPUs, unless a test clears it.
    bool filters_depth_compares = true;
    // What memory_usage reports. Nothing, like a backend that can't tell, unless a test sets it.
    std::optional<rhi::MemoryUsage> memory;
    // What take_gpu_frame_seconds hands out, oldest first.
    std::deque<double> gpu_frame_seconds;
    // What a frame capture returns. Without it, the device can't capture.
    std::optional<rhi::CapturedFrame> captured;
    // Compressed formats the device takes, besides the Rgba8 ones every device does.
    std::vector<rhi::TextureFormat> compressed_formats;
    // Each texture made, as it was described.
    std::vector<rhi::TextureDesc> textures;
    // Formats the device draws into, besides the Rgba8 ones every device does.
    std::vector<rhi::TextureFormat> render_target_formats;
    // Each pipeline made, as it was described, without its spans. A pipeline's handle index is its
    // place here, and binding one records "pipeline <index>".
    std::vector<rhi::PipelineDesc> pipelines;
    // Whether the device refuses to make pipelines from now on.
    bool refuse_pipelines = false;
    // What each pass into textures cleared its depth target to, or nothing for keeping it.
    std::vector<std::optional<float>> depth_clears;
    // What each pass that clears its color, into textures or the window, cleared it to.
    std::vector<rhi::ClearColor> color_clears;
    // Whether the device runs compute shaders and takes draws from buffers.
    bool computes = false;
    // Whether it has mesh shaders (ADR 0194).
    bool draws_meshes = false;
    // The ending of the files of shaders that need a newer form (ADR 0205).
    std::string newer_suffix = ".fake";
    std::vector<std::vector<std::byte>> mesh_draws;
    // Whether it traces rays (ADR 0200), and the meshes made for them, how many were destroyed, and
    // the instances of each scene built. A mesh's handle index is its place among those made.
    bool traces_rays = false;
    // Whether frames can have a second picture (ADR 0204), and may now.
    bool shows_pairs = false;
    bool uses_pairs = false;
    std::vector<rhi::RayMeshDesc> ray_meshes;
    int ray_meshes_destroyed = 0;
    std::vector<std::vector<rhi::RayInstance>> ray_scenes;
    // Whether building a scene fails, as without memory.
    bool refuse_ray_scenes = false;
    // The uniforms of every dispatch.
    std::vector<std::vector<std::byte>> dispatched;
};

class FakeDevice final : public rhi::Device, private rhi::CommandList {
public:
    explicit FakeDevice(FakeDeviceState& state) : m_state(state) {}

    core::Result<void> attach_surface(const platform::NativeWindow& window,
                                      platform::SurfaceSize size) override {
        m_state.last_window = window;
        if (m_state.attach_failures_left > 0) {
            --m_state.attach_failures_left;
            m_state.calls.emplace_back("attach_failed");
            return core::Error{core::ErrorCode::Unknown, "surface not ready"};
        }
        m_state.calls.push_back(std::format("attach {}x{}", size.width, size.height));
        return {};
    }

    void detach_surface() override {
        m_state.calls.emplace_back("detach");
    }

    void resize_surface(platform::SurfaceSize size) override {
        m_state.calls.push_back(std::format("resize {}x{}", size.width, size.height));
    }

    std::string_view shader_file_suffix() const override {
        return ".fake";
    }

    std::string_view newer_shader_file_suffix() const override {
        return m_state.newer_suffix;
    }

    std::optional<rhi::MemoryUsage> memory_usage() override {
        return m_state.memory;
    }

    std::optional<double> take_gpu_frame_seconds() override {
        if (m_state.gpu_frame_seconds.empty()) {
            return std::nullopt;
        }
        const double seconds = m_state.gpu_frame_seconds.front();
        m_state.gpu_frame_seconds.pop_front();
        return seconds;
    }

    bool supports_compute() const override {
        return m_state.computes;
    }
    bool supports_indirect_draws() const override {
        return m_state.computes;
    }
    bool supports_mesh_draws() const override {
        return m_state.draws_meshes;
    }
    bool supports_frame_pairs() const override {
        return m_state.shows_pairs;
    }
    void use_frame_pairs(bool enabled) override {
        m_state.uses_pairs = m_state.shows_pairs && enabled;
    }
    bool supports_ray_scenes() const override {
        return m_state.traces_rays;
    }
    core::Result<rhi::RayMeshHandle> create_ray_mesh(const rhi::RayMeshDesc& desc) override {
        if (desc.index_count % 3 != 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "not triangles"};
        }
        m_state.ray_meshes.push_back(desc);
        return rhi::RayMeshHandle{
            .index = static_cast<std::uint32_t>(m_state.ray_meshes.size() - 1), .generation = 1};
    }
    void destroy_ray_mesh(rhi::RayMeshHandle) override {
        ++m_state.ray_meshes_destroyed;
    }
    core::Result<rhi::PipelineHandle> create_compute_pipeline(rhi::ShaderHandle) override {
        m_state.pipelines.emplace_back();
        return rhi::PipelineHandle{
            .index = static_cast<std::uint32_t>(m_state.pipelines.size() - 1), .generation = 1};
    }

    core::Result<rhi::BufferHandle> create_buffer(rhi::BufferUsage,
                                                  std::span<const std::byte>) override {
        // Told apart only where buffers are what a test looks at.
        return rhi::BufferHandle{.index = m_state.computes ? ++m_next_buffer : 0, .generation = 1};
    }

    core::Result<rhi::TextureHandle> create_texture(const rhi::TextureDesc& desc,
                                                    std::span<const std::byte>) override {
        m_state.calls.push_back(std::format("texture {}x{}", desc.width, desc.height));
        m_state.textures.push_back(desc);
        return rhi::TextureHandle{.index = ++m_next_texture, .generation = 1};
    }

    bool supports_texture_format(rhi::TextureFormat format) const override {
        return !rhi::is_compressed(format) ||
               std::ranges::find(m_state.compressed_formats, format) !=
                   m_state.compressed_formats.end();
    }

    bool filters_depth_compares() const override {
        return m_state.filters_depth_compares;
    }

    bool supports_render_target(rhi::TextureFormat format) const override {
        return format == rhi::TextureFormat::Rgba8Srgb || format == rhi::TextureFormat::Rgba8Unorm ||
               std::ranges::find(m_state.render_target_formats, format) !=
                   m_state.render_target_formats.end();
    }

    core::Result<rhi::ShaderHandle> create_shader(rhi::ShaderStage,
                                                  std::span<const std::byte>) override {
        return rhi::ShaderHandle{.index = 0, .generation = 1};
    }

    core::Result<rhi::PipelineHandle> create_pipeline(const rhi::PipelineDesc& desc) override {
        if (m_state.refuse_pipelines) {
            return core::Error{core::ErrorCode::Unknown, "no more pipelines"};
        }
        rhi::PipelineDesc kept = desc;
        kept.attributes = {};
        kept.instance_attributes = {};
        m_state.pipelines.push_back(kept);
        return rhi::PipelineHandle{.index = static_cast<std::uint32_t>(m_state.pipelines.size() - 1),
                                   .generation = 1};
    }

    void destroy_texture(rhi::TextureHandle) override {}
    void destroy_buffer(rhi::BufferHandle) override {}
    void destroy_shader(rhi::ShaderHandle) override {}
    void destroy_pipeline(rhi::PipelineHandle) override {}

    core::Result<rhi::CommandList*> begin_frame() override {
        if (m_state.begin_frame_error.has_value()) {
            return *m_state.begin_frame_error;
        }
        m_state.calls.emplace_back("begin_frame");
        return m_state.frames_available ? static_cast<rhi::CommandList*>(this) : nullptr;
    }

    core::Result<void> end_frame() override {
        m_state.calls.emplace_back("end_frame");
        if (m_capture_requested) {
            m_capture_requested = false;
            m_captured = m_state.captured;
        }
        return {};
    }

    bool capture_next_frame() override {
        m_state.calls.emplace_back("capture");
        m_capture_requested = m_state.captured.has_value();
        return m_capture_requested;
    }

    std::optional<rhi::CapturedFrame> take_captured_frame() override {
        return std::exchange(m_captured, std::nullopt);
    }

private:
    void begin_render_pass(const rhi::ClearColor& color) override {
        m_state.color_clears.push_back(color);
    }
    void begin_render_pass(const rhi::RenderTargets& targets) override {
        m_state.calls.emplace_back("render_targets");
        m_state.depth_clears.push_back(targets.clear_depth);
        if (targets.color.is_valid() && targets.clear_color.has_value()) {
            m_state.color_clears.push_back(*targets.clear_color);
        }
    }
    void end_render_pass() override {}
    bool begin_second_picture() override {
        m_state.calls.emplace_back("second_picture");
        return m_state.uses_pairs;
    }
    void bind_pipeline(rhi::PipelineHandle pipeline) override {
        m_state.calls.push_back(std::format("pipeline {}", pipeline.index));
    }
    void bind_vertex_buffer(rhi::BufferHandle) override {}
    void bind_index_buffer(rhi::BufferHandle, rhi::IndexFormat) override {}
    void push_constants(std::span<const std::byte>) override {}

    void set_uniforms(std::span<const std::byte> data) override {
        m_state.last_uniforms.assign(data.begin(), data.end());
        m_state.calls.emplace_back("uniforms");
    }

    void set_draw_uniforms(std::span<const std::byte> data) override {
        m_state.last_draw_uniforms.assign(data.begin(), data.end());
        m_state.calls.push_back(std::format("draw_uniforms {}", data.size()));
    }

    void update_texture(rhi::TextureHandle texture, std::uint32_t first_row,
                        std::span<const std::byte> rows) override {
        m_state.last_texture_update.assign(rows.begin(), rows.end());
        m_state.calls.push_back(std::format("update_texture {} {} {}", texture.index, first_row,
                                            rows.size()));
    }

    void bind_texture(std::uint32_t slot, rhi::TextureHandle texture) override {
        const std::uint32_t index = texture.is_valid() ? texture.index : 0;
        m_state.calls.push_back(slot == 0 ? std::format("bind_texture {}", index)
                                          : std::format("bind_texture {} at {}", index, slot));
    }

    void draw_indexed(std::uint32_t count) override {
        m_state.calls.push_back(std::format("draw {}", count));
    }

    void draw_indexed_range(std::uint32_t first, std::uint32_t count) override {
        m_state.calls.push_back(std::format("draw {}+{}", first, count));
    }

    bool draw_vertices(std::span<const std::byte> vertices, std::uint32_t count) override {
        m_state.calls.push_back(std::format("vertices {}", count));
        m_state.last_vertices.assign(vertices.begin(), vertices.end());
        return true;
    }

    bool bind_frame_geometry(std::span<const std::byte> vertices,
                             std::span<const std::uint32_t> indices) override {
        m_state.calls.push_back(std::format("geometry {} {}", vertices.size(), indices.size()));
        return true;
    }

    bool bind_instances(std::span<const std::byte> instances) override {
        m_state.calls.push_back(std::format("instances {}", instances.size()));
        m_state.last_instances.assign(instances.begin(), instances.end());
        m_state.instances.push_back(m_state.last_instances);
        return true;
    }
    void bind_instance_buffer(rhi::BufferHandle buffer, std::uint64_t offset) override {
        m_state.calls.push_back(std::format("instance buffer {} from {}", buffer.index, offset));
    }

    void draw_indexed_instanced(std::uint32_t first, std::uint32_t count,
                                std::uint32_t instances) override {
        m_state.calls.push_back(std::format("draw {}+{} x{}", first, count, instances));
    }

    void draw_mesh_tasks(std::uint32_t groups) override {
        m_state.mesh_draws.push_back(m_state.last_draw_uniforms);
        m_state.calls.push_back(std::format("mesh tasks {}", groups));
    }

    void draw_indexed_indirect(rhi::BufferHandle arguments, std::uint64_t offset) override {
        m_state.calls.push_back(std::format("indirect {} from {}", arguments.index, offset));
    }

    void bind_storage_buffer(std::uint32_t slot, rhi::BufferHandle buffer) override {
        m_state.calls.push_back(std::format("storage {} at {}", buffer.index, slot));
    }
    void dispatch(rhi::PipelineHandle pipeline, std::array<std::uint32_t, 3> groups) override {
        m_state.dispatched.push_back(m_state.last_uniforms);
        m_state.calls.push_back(std::format("dispatch {} {}x{}x{}", pipeline.index, groups[0],
                                            groups[1], groups[2]));
    }
    bool build_ray_scene(std::span<const rhi::RayInstance> instances) override {
        if (!m_state.traces_rays || m_state.refuse_ray_scenes) {
            return false;
        }
        m_state.ray_scenes.emplace_back(instances.begin(), instances.end());
        m_state.calls.push_back(std::format("ray scene {}", instances.size()));
        return true;
    }
    void set_scissor(std::optional<rhi::ScissorRect> rect) override {
        m_state.calls.push_back(rect.has_value() ? std::format("scissor {} {} {} {}", rect->x,
                                                               rect->y, rect->width, rect->height)
                                                 : std::string("scissor off"));
    }

    FakeDeviceState& m_state;
    std::uint32_t m_next_buffer = 100;
    std::uint32_t m_next_texture = 0;
    std::optional<rhi::CapturedFrame> m_captured;
    bool m_capture_requested = false;
};

} // namespace dream::renderer::tests
