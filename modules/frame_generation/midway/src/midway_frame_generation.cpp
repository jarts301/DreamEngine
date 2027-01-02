// Makes the picture halfway between two frames from how everything moved (ADR 0204), which the
// renderer knows from its first pass, with three passes of fragment shaders.

#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/frame_generation/frame_generation.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace dream::modules {
namespace {

using namespace frame_generation;
using core::Vec4;

// What the first two passes write: movements and distances.
constexpr rhi::TextureFormat k_format = rhi::TextureFormat::Rgba16Float;
constexpr rhi::TextureFormat k_target_format = rhi::TextureFormat::Rgba8Srgb;
// Squares are this share of the scene's height. What moves is found from up to one of them away,
// which is where it is halfway when it moves by two.
constexpr std::uint32_t k_tiles_down = 40;

struct Corner {
    std::array<float, 2> position;
    std::array<float, 2> uv;
};

// One triangle that covers the whole target.
constexpr std::array<Corner, 3> k_triangle{{
    {{-1.0f, -1.0f}, {0.0f, 1.0f}},
    {{3.0f, -1.0f}, {2.0f, 1.0f}},
    {{-1.0f, 3.0f}, {0.0f, -1.0f}},
}};

// As midway_look.slang, midway_tiles.slang and midway_draw.slang have them.
struct LookConstants {
    std::array<Vec4, 4> clip_to_last;
    Vec4 scene;
};
static_assert(sizeof(LookConstants) <= rhi::k_max_push_constant_size);

struct TilesConstants {
    Vec4 scene;
};

struct DrawConstants {
    Vec4 scene;
    Vec4 picture;
};

class MidwayFrameGenerator final : public FrameGenerator {
public:
    MidwayFrameGenerator() = default;

    ~MidwayFrameGenerator() override {
        if (m_device != nullptr) {
            destroy(m_made);
            destroy_textures();
        }
    }

    MidwayFrameGenerator(const MidwayFrameGenerator&) = delete;
    MidwayFrameGenerator& operator=(const MidwayFrameGenerator&) = delete;

    core::Result<void> start(rhi::Device& device) override {
        if (!device.supports_render_target(k_format)) {
            return core::Error{core::ErrorCode::Unknown,
                               "the graphics card draws into no targets of half floats"};
        }
        m_device = &device;
        return {};
    }

    core::Result<void> load_shaders(const FileReader& read_file) override {
        Made made;
        if (const core::Result<void> result = make(read_file, made); !result.has_value()) {
            destroy(made);
            return result;
        }
        destroy(std::exchange(m_made, made));
        return {};
    }

    bool generate(rhi::CommandList& commands, const Frame& frame) override {
        m_frame.reset();
        if (!m_made.pipelines[0].is_valid() || !frame.color.is_valid() || !frame.depth.is_valid() ||
            !frame.motion.is_valid() || frame.size.width == 0 || frame.size.height == 0 ||
            frame.scene_size.width == 0 || frame.scene_size.height == 0 || !fit(frame.scene_size)) {
            m_follows = false;
            return false;
        }
        const bool follows = m_follows && !frame.starts_over && frame.last_color.is_valid();
        m_newest = 1 - m_newest;
        m_follows = true;
        const auto width = static_cast<float>(frame.scene_size.width);
        const auto height = static_cast<float>(frame.scene_size.height);
        pass(commands, m_looks[m_newest], m_made.pipelines[0],
             LookConstants{.clip_to_last = frame.clip_to_last.columns,
                           .scene = Vec4{width, height, frame.z_near, frame.z_far}},
             frame.motion, frame.depth);
        if (!follows) {
            // The next frame reads what was just kept.
            return false;
        }
        pass(commands, m_tiles, m_made.pipelines[1], TilesConstants{.scene = scene()},
             m_looks[m_newest], {});
        m_frame = frame;
        return true;
    }

    void draw(rhi::CommandList& commands, std::optional<rhi::TextureFormat> target) override {
        if (!m_frame.has_value()) {
            return;
        }
        commands.bind_pipeline(m_made.pipelines[target.has_value() ? 3 : 2]);
        commands.bind_texture(0, m_looks[m_newest]);
        commands.bind_texture(3, m_looks[1 - m_newest]);
        commands.bind_texture(4, m_tiles);
        commands.bind_texture(8, m_frame->color);
        commands.bind_texture(9, m_frame->last_color);
        const DrawConstants constants{.scene = scene(),
                                      .picture = Vec4{static_cast<float>(m_frame->size.width),
                                                      static_cast<float>(m_frame->size.height),
                                                      0.0f, 0.0f}};
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        draw_triangle(commands);
    }

    std::string_view describe() const override {
        return "a picture halfway between each two frames, from how everything moved";
    }

private:
    struct Made {
        std::array<rhi::ShaderHandle, 6> shaders;
        // The look, the squares, and the picture into the window and into a target.
        std::array<rhi::PipelineHandle, 4> pipelines;
    };

    // The scene's size in pixels, and that of a square.
    Vec4 scene() const {
        return {static_cast<float>(m_scene_size.width), static_cast<float>(m_scene_size.height),
                static_cast<float>(m_tile), 0.0f};
    }

    void destroy(const Made& made) {
        for (const rhi::PipelineHandle pipeline : made.pipelines) {
            m_device->destroy_pipeline(pipeline);
        }
        for (const rhi::ShaderHandle shader : made.shaders) {
            m_device->destroy_shader(shader);
        }
    }

    void destroy_textures() {
        for (rhi::TextureHandle* const texture : {&m_looks[0], &m_looks[1], &m_tiles}) {
            m_device->destroy_texture(std::exchange(*texture, {}));
        }
    }

    core::Result<void> make(const FileReader& read_file, Made& made) {
        constexpr std::array k_names{"midway_look", "midway_tiles", "midway_draw"};
        for (std::size_t index = 0; index < made.shaders.size(); ++index) {
            const bool vertex = index % 2 == 0;
            const auto code =
                read_file(std::format("assets:/shaders/{}.{}{}", k_names[index / 2],
                                      vertex ? "vert" : "frag", m_device->shader_file_suffix()));
            if (!code.has_value()) {
                return code.error();
            }
            const core::Result<rhi::ShaderHandle> shader = m_device->create_shader(
                vertex ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment, code.value());
            if (!shader.has_value()) {
                return shader.error();
            }
            made.shaders[index] = shader.value();
        }

        constexpr std::array k_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(Corner, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(Corner, uv)},
        };
        struct Wanted {
            std::size_t shader;
            std::optional<rhi::TextureFormat> target;
        };
        const std::array wanted{Wanted{0, k_format}, Wanted{1, k_format}, Wanted{2, std::nullopt},
                                Wanted{2, k_target_format}};
        for (std::size_t index = 0; index < wanted.size(); ++index) {
            const core::Result<rhi::PipelineHandle> pipeline =
                m_device->create_pipeline(rhi::PipelineDesc{
                    .vertex_shader = made.shaders[wanted[index].shader * 2],
                    .fragment_shader = made.shaders[wanted[index].shader * 2 + 1],
                    .vertex_stride = sizeof(Corner),
                    .attributes = k_attributes,
                    .depth_test = false,
                    .cull = rhi::CullMode::None,
                    .color_target = wanted[index].target,
                });
            if (!pipeline.has_value()) {
                return pipeline.error();
            }
            made.pipelines[index] = pipeline.value();
        }
        return {};
    }

    // Makes the textures, or says there are none, once for each size.
    bool fit(platform::SurfaceSize size) {
        if (size == m_scene_size) {
            return m_tiles.is_valid();
        }
        m_scene_size = size;
        m_follows = false;
        m_tile = (size.height + k_tiles_down - 1) / k_tiles_down;
        destroy_textures();
        const platform::SurfaceSize tiles{(size.width + m_tile - 1) / m_tile,
                                          (size.height + m_tile - 1) / m_tile};
        for (const auto& [out, wanted] :
             {std::pair{&m_looks[0], size}, std::pair{&m_looks[1], size},
              std::pair{&m_tiles, tiles}}) {
            const core::Result<rhi::TextureHandle> made =
                m_device->create_texture(rhi::TextureDesc{.width = wanted.width,
                                                          .height = wanted.height,
                                                          .format = k_format,
                                                          .generate_mipmaps = false,
                                                          .render_target = true},
                                         {});
            if (!made.has_value()) {
                DREAM_LOG_WARNING("No pictures are made between frames: {}", made.error().message);
                destroy_textures();
                return false;
            }
            *out = made.value();
        }
        return true;
    }

    template <typename Constants> void pass(rhi::CommandList& commands, rhi::TextureHandle target,
                                            rhi::PipelineHandle pipeline,
                                            const Constants& constants, rhi::TextureHandle first,
                                            rhi::TextureHandle depth) const {
        commands.begin_render_pass(
            rhi::RenderTargets{.color = target, .clear_depth = std::nullopt});
        commands.bind_pipeline(pipeline);
        commands.bind_texture(0, first);
        if (depth.is_valid()) {
            commands.bind_texture(rhi::k_depth_read_slot, depth);
        }
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        draw_triangle(commands);
        commands.end_render_pass();
    }

    static void draw_triangle(rhi::CommandList& commands) {
        commands.draw_vertices(std::as_bytes(std::span(k_triangle)),
                               static_cast<std::uint32_t>(k_triangle.size()));
    }

    rhi::Device* m_device = nullptr;
    Made m_made;
    // This frame's and the last one's, in turn.
    std::array<rhi::TextureHandle, 2> m_looks;
    std::size_t m_newest = 0;
    rhi::TextureHandle m_tiles;
    platform::SurfaceSize m_scene_size;
    std::uint32_t m_tile = 1;
    // Whether the textures hold the last frame.
    bool m_follows = false;
    // What draw reads, while there is a picture to draw.
    std::optional<Frame> m_frame;
};

core::Result<std::unique_ptr<FrameGenerator>> create(const core::Config& /*config*/) {
    return std::unique_ptr<FrameGenerator>{std::make_unique<MidwayFrameGenerator>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_frame_generation_midway(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<FrameGenerator>{.name = "midway", .create = &create});
}

} // namespace dream::modules
