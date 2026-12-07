#pragma once

#include "dream/rhi/rhi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace dream::particles::tests {

// A graphics device that runs compute shaders and does nothing, for the module's tests. Modules
// don't link backends, the null one included, so the tests carry their own.
class FakeDevice final : public rhi::Device, private rhi::CommandList {
public:
    core::Result<void> attach_surface(const platform::NativeWindow& /*window*/,
                                      platform::SurfaceSize /*size*/) override {
        return {};
    }
    void detach_surface() override {}
    void resize_surface(platform::SurfaceSize /*size*/) override {}

    std::string_view shader_file_suffix() const override {
        return ".fake";
    }

    bool supports_compute() const override {
        return true;
    }

    core::Result<rhi::BufferHandle> create_buffer(rhi::BufferUsage /*usage*/,
                                                  std::span<const std::byte> /*contents*/) override {
        return rhi::BufferHandle{.index = ++m_next, .generation = 1};
    }
    core::Result<rhi::TextureHandle> create_texture(const rhi::TextureDesc& /*desc*/,
                                                    std::span<const std::byte> /*pixels*/) override {
        return rhi::TextureHandle{.index = ++m_next, .generation = 1};
    }
    core::Result<rhi::ShaderHandle> create_shader(rhi::ShaderStage /*stage*/,
                                                  std::span<const std::byte> /*code*/) override {
        return rhi::ShaderHandle{.index = ++m_next, .generation = 1};
    }
    core::Result<rhi::PipelineHandle> create_pipeline(const rhi::PipelineDesc& /*desc*/) override {
        return rhi::PipelineHandle{.index = ++m_next, .generation = 1};
    }
    core::Result<rhi::PipelineHandle> create_compute_pipeline(rhi::ShaderHandle /*shader*/) override {
        return rhi::PipelineHandle{.index = ++m_next, .generation = 1};
    }

    void destroy_buffer(rhi::BufferHandle /*buffer*/) override {}
    void destroy_texture(rhi::TextureHandle /*texture*/) override {}
    void destroy_shader(rhi::ShaderHandle /*shader*/) override {}
    void destroy_pipeline(rhi::PipelineHandle /*pipeline*/) override {}

    core::Result<rhi::CommandList*> begin_frame() override {
        return static_cast<rhi::CommandList*>(this);
    }
    core::Result<void> end_frame() override {
        return {};
    }

private:
    void begin_render_pass(const rhi::ClearColor& /*color*/) override {}
    void begin_render_pass(const rhi::RenderTargets& /*targets*/) override {}
    void end_render_pass() override {}
    void bind_pipeline(rhi::PipelineHandle /*pipeline*/) override {}
    void bind_vertex_buffer(rhi::BufferHandle /*buffer*/) override {}
    void bind_index_buffer(rhi::BufferHandle /*buffer*/, rhi::IndexFormat /*format*/) override {}
    void push_constants(std::span<const std::byte> /*data*/) override {}
    void set_uniforms(std::span<const std::byte> /*data*/) override {}
    void set_draw_uniforms(std::span<const std::byte> /*data*/) override {}
    void update_texture(rhi::TextureHandle /*texture*/, std::uint32_t /*first_row*/,
                        std::span<const std::byte> /*rows*/) override {}
    void bind_texture(std::uint32_t /*slot*/, rhi::TextureHandle /*texture*/) override {}
    void draw_indexed(std::uint32_t /*index_count*/) override {}
    void draw_indexed_range(std::uint32_t /*first_index*/, std::uint32_t /*index_count*/) override {}
    bool draw_vertices(std::span<const std::byte> /*vertices*/,
                       std::uint32_t /*vertex_count*/) override {
        return true;
    }
    bool bind_frame_geometry(std::span<const std::byte> /*vertices*/,
                             std::span<const std::uint32_t> /*indices*/) override {
        return true;
    }
    bool bind_instances(std::span<const std::byte> /*instances*/) override {
        return true;
    }
    void bind_instance_buffer(rhi::BufferHandle /*buffer*/, std::uint64_t /*offset*/) override {}
    void draw_indexed_instanced(std::uint32_t /*first_index*/, std::uint32_t /*index_count*/,
                                std::uint32_t /*instance_count*/) override {}
    void set_scissor(std::optional<rhi::ScissorRect> /*rect*/) override {}
    void bind_storage_buffer(std::uint32_t /*slot*/, rhi::BufferHandle /*buffer*/) override {}
    void dispatch(rhi::PipelineHandle /*pipeline*/,
                  std::array<std::uint32_t, 3> /*groups*/) override {}

    std::uint32_t m_next = 0;
};

} // namespace dream::particles::tests
