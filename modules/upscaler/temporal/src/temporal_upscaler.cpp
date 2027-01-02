// Enlarges the scene while its frames are added up (ADR 0203), in the place of the renderer's
// temporal anti-aliasing: each smaller frame is drawn a fraction of a pixel off from the last, so
// together they have about what a frame of the window's size has.

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/upscaler/upscaler.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace dream::modules {
namespace {

using namespace upscaler;
using core::Vec4;

// What is added to, with the samples counted in its opacity, and what the first pass found.
constexpr rhi::TextureFormat k_format = rhi::TextureFormat::Rgba16Float;
// How many whole samples a pixel of the window remembers at most. Of a scene half as large, a
// frame brings about a third of one.
constexpr float k_most_samples = 12.0f;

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

// As temporal_look.slang, temporal_add.slang and temporal_sharpen.slang have them.
struct LookConstants {
    std::array<Vec4, 4> clip_to_last;
    Vec4 scene;
    Vec4 last;
};
static_assert(sizeof(LookConstants) <= rhi::k_max_push_constant_size);

struct AddConstants {
    Vec4 sizes;
    Vec4 frame;
};

struct SharpenConstants {
    Vec4 picture;
};

class TemporalUpscaler final : public Upscaler {
public:
    explicit TemporalUpscaler(float sharpness)
        : m_sharpness(sharpness),
          m_description(std::format("adding up frames, sharpened by {}", sharpness)) {}

    ~TemporalUpscaler() override {
        if (m_device != nullptr) {
            destroy(m_made);
            destroy_textures();
        }
    }

    TemporalUpscaler(const TemporalUpscaler&) = delete;
    TemporalUpscaler& operator=(const TemporalUpscaler&) = delete;

    core::Result<void> start(rhi::Device& device) override {
        if (!device.supports_render_target(k_format)) {
            return core::Error{core::ErrorCode::Unknown,
                               "The graphics card draws into no targets of half floats"};
        }
        m_device = &device;
        // Half as large, where the card has it.
        m_output_format = device.supports_render_target(rhi::TextureFormat::Rg11B10Float)
                              ? rhi::TextureFormat::Rg11B10Float
                              : k_format;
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

    // One finished frame has nothing to add: the renderer stretches it.
    bool upscale(rhi::CommandList& /*commands*/, const Picture& /*picture*/,
                 platform::SurfaceSize /*output*/) override {
        return false;
    }
    void draw(rhi::CommandList& /*commands*/,
              std::optional<rhi::TextureFormat> /*target*/) override {}

    bool adds_up_frames() const override {
        return m_made.pipelines[0].is_valid();
    }

    rhi::TextureHandle add_up(rhi::CommandList& commands, const Scene& scene,
                              platform::SurfaceSize output) override {
        if (!adds_up_frames() || !scene.color.is_valid() || !scene.depth.is_valid() ||
            !scene.motion.is_valid() || scene.size.width == 0 || scene.size.height == 0 ||
            output.width == 0 || output.height == 0 || !fit(scene.size, output)) {
            return {};
        }
        const bool follows = m_follows && !scene.starts_over;
        const std::size_t older = m_newest;
        m_newest = 1 - older;
        const auto width = static_cast<float>(scene.size.width);
        const auto height = static_cast<float>(scene.size.height);
        const auto output_width = static_cast<float>(output.width);
        const auto output_height = static_cast<float>(output.height);

        pass(commands, m_looks[m_newest], m_made.pipelines[0],
             LookConstants{.clip_to_last = scene.clip_to_last.columns,
                           .scene = Vec4{width, height, scene.z_near, scene.z_far},
                           .last = Vec4{follows ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f}},
             {{{0, scene.motion},
               {rhi::k_depth_read_slot, scene.depth},
               {3, follows ? m_looks[older] : rhi::TextureHandle{}}}});
        pass(commands, m_histories[m_newest], m_made.pipelines[1],
             AddConstants{.sizes = Vec4{width, height, output_width, output_height},
                          .frame = Vec4{scene.jitter.x, scene.jitter.y, k_most_samples,
                                        follows ? 1.0f : 0.0f}},
             {{{0, scene.color},
               {3, m_looks[m_newest]},
               {8, follows ? m_histories[older] : rhi::TextureHandle{}}}});
        pass(commands, m_sharpened, m_made.pipelines[2],
             SharpenConstants{.picture = Vec4{output_width, output_height, m_sharpness, 0.0f}},
             {{{0, m_histories[m_newest]}, {}, {}}});
        m_follows = true;
        return m_sharpened;
    }

    std::string_view describe() const override {
        return m_description;
    }

private:
    struct Made {
        std::array<rhi::ShaderHandle, 6> shaders;
        // The look, the adding up and the sharpening.
        std::array<rhi::PipelineHandle, 3> pipelines;
    };
    struct Read {
        std::uint32_t slot = 0;
        rhi::TextureHandle texture;
    };

    void destroy(const Made& made) {
        for (const rhi::PipelineHandle pipeline : made.pipelines) {
            m_device->destroy_pipeline(pipeline);
        }
        for (const rhi::ShaderHandle shader : made.shaders) {
            m_device->destroy_shader(shader);
        }
    }

    void destroy_textures() {
        for (rhi::TextureHandle* const texture :
             {&m_looks[0], &m_looks[1], &m_histories[0], &m_histories[1], &m_sharpened}) {
            m_device->destroy_texture(std::exchange(*texture, {}));
        }
    }

    core::Result<void> make(const FileReader& read_file, Made& made) {
        constexpr std::array k_names{"temporal_look", "temporal_look",    "temporal_add",
                                     "temporal_add",  "temporal_sharpen", "temporal_sharpen"};
        for (std::size_t index = 0; index < k_names.size(); ++index) {
            const bool vertex = index % 2 == 0;
            const auto code =
                read_file(std::format("assets:/shaders/{}.{}{}", k_names[index],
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
        const std::array formats{k_format, k_format, m_output_format};
        for (std::size_t index = 0; index < made.pipelines.size(); ++index) {
            const core::Result<rhi::PipelineHandle> pipeline =
                m_device->create_pipeline(rhi::PipelineDesc{
                    .vertex_shader = made.shaders[index * 2],
                    .fragment_shader = made.shaders[index * 2 + 1],
                    .vertex_stride = sizeof(Corner),
                    .attributes = k_attributes,
                    .depth_test = false,
                    .cull = rhi::CullMode::None,
                    .color_target = formats[index],
                });
            if (!pipeline.has_value()) {
                return pipeline.error();
            }
            made.pipelines[index] = pipeline.value();
        }
        return {};
    }

    // Makes the textures, or says there are none, once for each pair of sizes.
    bool fit(platform::SurfaceSize scene, platform::SurfaceSize output) {
        if (scene == m_scene_size && output == m_output_size) {
            return m_sharpened.is_valid();
        }
        m_scene_size = scene;
        m_output_size = output;
        m_follows = false;
        destroy_textures();
        struct Wanted {
            rhi::TextureHandle* out;
            platform::SurfaceSize size;
            rhi::TextureFormat format;
        };
        for (const Wanted& wanted :
             {Wanted{&m_looks[0], scene, k_format}, Wanted{&m_looks[1], scene, k_format},
              Wanted{&m_histories[0], output, k_format}, Wanted{&m_histories[1], output, k_format},
              Wanted{&m_sharpened, output, m_output_format}}) {
            const core::Result<rhi::TextureHandle> made =
                m_device->create_texture(rhi::TextureDesc{.width = wanted.size.width,
                                                          .height = wanted.size.height,
                                                          .format = wanted.format,
                                                          .generate_mipmaps = false,
                                                          .render_target = true},
                                         {});
            if (!made.has_value()) {
                DREAM_LOG_WARNING("Frames aren't added up at the window's size: {}",
                                  made.error().message);
                destroy_textures();
                return false;
            }
            *wanted.out = made.value();
        }
        return true;
    }

    template <typename Constants>
    void pass(rhi::CommandList& commands, rhi::TextureHandle target, rhi::PipelineHandle pipeline,
              const Constants& constants, const std::array<Read, 3>& reads) const {
        commands.begin_render_pass(
            rhi::RenderTargets{.color = target, .clear_depth = std::nullopt});
        commands.bind_pipeline(pipeline);
        for (const Read& read : reads) {
            if (read.texture.is_valid()) {
                commands.bind_texture(read.slot, read.texture);
            }
        }
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        commands.draw_vertices(std::as_bytes(std::span(k_triangle)),
                               static_cast<std::uint32_t>(k_triangle.size()));
        commands.end_render_pass();
    }

    rhi::Device* m_device = nullptr;
    float m_sharpness;
    std::string m_description;
    rhi::TextureFormat m_output_format = k_format;
    Made m_made;
    // This frame's and the last one's, in turn.
    std::array<rhi::TextureHandle, 2> m_looks;
    std::array<rhi::TextureHandle, 2> m_histories;
    std::size_t m_newest = 0;
    rhi::TextureHandle m_sharpened;
    platform::SurfaceSize m_scene_size;
    platform::SurfaceSize m_output_size;
    // Whether the textures hold the last frame.
    bool m_follows = false;
};

core::Result<std::unique_ptr<Upscaler>> create(const core::Config& config) {
    double sharpness = 0.5;
    if (config.contains("upscaler.sharpness")) {
        const std::optional<double> given = config.get_float("upscaler.sharpness");
        if (!given.has_value() || !(*given >= 0.0 && *given <= 1.0)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'upscaler.sharpness' must be a number from 0 to 1"};
        }
        sharpness = *given;
    }
    return std::unique_ptr<Upscaler>{
        std::make_unique<TemporalUpscaler>(static_cast<float>(sharpness))};
}

} // namespace

[[nodiscard]] core::Result<void> register_upscaler_temporal(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Upscaler>{.name = "temporal", .create = &create});
}

} // namespace dream::modules
