// AMD FidelityFX Super Resolution 1 (ADR 0167): enlarges the picture along its edges into a
// texture as large as the window, then sharpens that onto the window.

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

// The picture stays encoded as sRGB has it between the passes, as AMD made them for.
constexpr rhi::TextureFormat k_format = rhi::TextureFormat::Rgba8Unorm;
// Where the passes read it.
constexpr std::uint32_t k_picture_slot = 1;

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

// As fsr_screen.slang has it.
struct Constants {
    std::array<float, 4> picture;
};

class FsrUpscaler final : public Upscaler {
public:
    explicit FsrUpscaler(float sharpness)
        : m_sharpness(sharpness),
          m_description(std::format("AMD FSR 1, sharpened by {}", sharpness)) {}

    ~FsrUpscaler() override {
        if (m_device != nullptr) {
            destroy(m_made);
            m_device->destroy_texture(m_enlarged);
        }
    }

    FsrUpscaler(const FsrUpscaler&) = delete;
    FsrUpscaler& operator=(const FsrUpscaler&) = delete;

    core::Result<void> start(rhi::Device& device) override {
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

    bool upscale(rhi::CommandList& commands, const Picture& picture,
                 platform::SurfaceSize output) override {
        if (!m_made.enlarge.is_valid() || !picture.color.is_valid() || output.width == 0 ||
            output.height == 0 || !fit(output)) {
            return false;
        }
        commands.begin_render_pass(rhi::RenderTargets{.color = m_enlarged});
        draw_triangle(commands, m_made.enlarge, picture.color, picture.size);
        commands.end_render_pass();
        return true;
    }

    void draw(rhi::CommandList& commands, std::optional<rhi::TextureFormat> target) override {
        draw_triangle(commands, target.has_value() ? m_made.sharpen_target : m_made.sharpen_window,
                      m_enlarged, m_size);
    }

    std::string_view describe() const override {
        return m_description;
    }

private:
    struct Made {
        std::array<rhi::ShaderHandle, 4> shaders;
        rhi::PipelineHandle enlarge;
        // Onto the window, and into a target in its place.
        rhi::PipelineHandle sharpen_window;
        rhi::PipelineHandle sharpen_target;
    };

    void destroy(const Made& made) {
        for (const rhi::PipelineHandle pipeline :
             {made.enlarge, made.sharpen_window, made.sharpen_target}) {
            m_device->destroy_pipeline(pipeline);
        }
        for (const rhi::ShaderHandle shader : made.shaders) {
            m_device->destroy_shader(shader);
        }
    }

    core::Result<void> make(const FileReader& read_file, Made& made) {
        constexpr std::array k_names{"fsr_enlarge.vert", "fsr_enlarge.frag", "fsr_sharpen.vert",
                                     "fsr_sharpen.frag"};
        for (std::size_t index = 0; index < k_names.size(); ++index) {
            const auto code = read_file(std::format("assets:/shaders/{}{}", k_names[index],
                                                    m_device->shader_file_suffix()));
            if (!code.has_value()) {
                return code.error();
            }
            const core::Result<rhi::ShaderHandle> shader = m_device->create_shader(
                index % 2 == 0 ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment,
                code.value());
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
            std::size_t first_shader;
            std::optional<rhi::TextureFormat> target;
            rhi::PipelineHandle* out;
        };
        for (const Wanted& wanted :
             {Wanted{0, k_format, &made.enlarge}, Wanted{2, std::nullopt, &made.sharpen_window},
              Wanted{2, rhi::TextureFormat::Rgba8Srgb, &made.sharpen_target}}) {
            const core::Result<rhi::PipelineHandle> pipeline =
                m_device->create_pipeline(rhi::PipelineDesc{
                    .vertex_shader = made.shaders[wanted.first_shader],
                    .fragment_shader = made.shaders[wanted.first_shader + 1],
                    .vertex_stride = sizeof(Corner),
                    .attributes = k_attributes,
                    .depth_test = false,
                    .cull = rhi::CullMode::None,
                    .color_target = wanted.target,
                });
            if (!pipeline.has_value()) {
                return pipeline.error();
            }
            *wanted.out = pipeline.value();
        }
        return {};
    }

    // Makes the texture for the enlarged picture, or says there is none, once for each size.
    bool fit(platform::SurfaceSize size) {
        if (size == m_size) {
            return m_enlarged.is_valid();
        }
        m_size = size;
        m_device->destroy_texture(std::exchange(m_enlarged, {}));
        const core::Result<rhi::TextureHandle> made =
            m_device->create_texture(rhi::TextureDesc{.width = size.width,
                                                      .height = size.height,
                                                      .format = k_format,
                                                      .generate_mipmaps = false,
                                                      .render_target = true},
                                     {});
        if (!made.has_value()) {
            DREAM_LOG_WARNING("Pictures are stretched, not upscaled: {}", made.error().message);
            return false;
        }
        m_enlarged = made.value();
        return true;
    }

    void draw_triangle(rhi::CommandList& commands, rhi::PipelineHandle pipeline,
                       rhi::TextureHandle picture, platform::SurfaceSize size) const {
        const Constants constants{.picture = {static_cast<float>(size.width),
                                              static_cast<float>(size.height), m_sharpness, 0.0f}};
        commands.bind_pipeline(pipeline);
        commands.bind_texture(k_picture_slot, picture);
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        commands.draw_vertices(std::as_bytes(std::span(k_triangle)),
                               static_cast<std::uint32_t>(k_triangle.size()));
    }

    rhi::Device* m_device = nullptr;
    float m_sharpness;
    std::string m_description;
    Made m_made;
    rhi::TextureHandle m_enlarged;
    platform::SurfaceSize m_size;
};

core::Result<std::unique_ptr<Upscaler>> create(const core::Config& config) {
    double sharpness = 0.8;
    if (config.contains("upscaler.sharpness")) {
        const std::optional<double> given = config.get_float("upscaler.sharpness");
        if (!given.has_value() || !(*given >= 0.0 && *given <= 1.0)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'upscaler.sharpness' must be a number from 0 to 1"};
        }
        sharpness = *given;
    }
    return std::unique_ptr<Upscaler>{std::make_unique<FsrUpscaler>(static_cast<float>(sharpness))};
}

} // namespace

[[nodiscard]] core::Result<void> register_upscaler_fsr(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Upscaler>{.name = "fsr", .create = &create});
}

} // namespace dream::modules
