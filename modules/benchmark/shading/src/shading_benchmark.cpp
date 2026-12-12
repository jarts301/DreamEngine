// Times the GPU over pixels shaded much as the renderer shades them (ADR 0105).
//
// The device only tells how long whole frames took, so some frames get the benchmark's drawing and
// others don't, and the difference is what it cost. The drawing grows until that difference stands
// out from the frames' own variation, which takes a fast GPU far more pixels than a slow one.
//
// Some devices, such as older Mali GPUs under Vulkan, can't tell even that. There only the time
// between frames is left, which shows the GPU's work once that is what frames wait for. So the
// drawing grows until frames come clearly later, then by half as much again, and the difference
// between those two is what the extra half cost. Frames are slower for a second or two meanwhile.

#include "dream/benchmark/benchmark.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace benchmark;

// Changes with the shader or with what is drawn, so older scores are measured again.
constexpr std::string_view k_workload = "shading-1";

constexpr std::uint32_t k_target_size = 512;
constexpr double k_target_megapixels = k_target_size * k_target_size / 1.0e6;
constexpr std::uint32_t k_texture_size = 64;
// The difference to reach: enough to stand out, and little enough to leave no stutter.
constexpr double k_wanted_seconds = 0.0025;
constexpr double k_enough_seconds = 0.0015;
constexpr std::uint32_t k_most_layers = 512;
// Less than this for the most layers is no GPU's speed: it is a device whose times don't tell.
constexpr double k_least_seconds = 0.0001;
// The game's first frames load things and wait on shaders, so they are let pass.
constexpr int k_frames_to_wait = 20;
// Times arriving after a change of work may still be of frames from before it.
constexpr int k_times_to_skip = 6;
constexpr int k_times_to_keep = 9;
// After enough layers are found, this many more comparisons, of which the fastest counts: other
// programs, and a phone's clocks still rising, only ever make the GPU look slower.
constexpr int k_comparisons = 3;
// Frames without a single time before deciding the device can't tell, and at most in all.
constexpr int k_frames_without_times = 60;
constexpr int k_most_frames = 900;
// For a device without times: how many frames pass after a change of work, as many may be under way
// already, and how many are averaged, as screens show frames at uneven intervals.
constexpr int k_intervals_to_skip = 5;
constexpr int k_intervals_to_keep = 14;
// How much later frames must come to be waiting for the GPU.
constexpr double k_clearly_later_seconds = 0.005;
// Frames this far apart, this many in a row, while the times say the work costs nothing.
constexpr double k_suffering_seconds = 0.08;
constexpr int k_late_frames_to_believe = 3;

struct Corner {
    float position[2];
    float uv[2];
};

constexpr std::array<Corner, 3> k_triangle{{
    {{-1.0f, -1.0f}, {0.0f, 1.0f}},
    {{3.0f, -1.0f}, {2.0f, 1.0f}},
    {{-1.0f, 3.0f}, {0.0f, -1.0f}},
}};

class ShadingBenchmark final : public Benchmark {
public:
    ShadingBenchmark() = default;
    ShadingBenchmark(const ShadingBenchmark&) = delete;
    ShadingBenchmark& operator=(const ShadingBenchmark&) = delete;

    ~ShadingBenchmark() override {
        if (m_device != nullptr) {
            m_device->destroy_pipeline(m_pipeline);
            m_device->destroy_shader(m_vertex);
            m_device->destroy_shader(m_fragment);
            m_device->destroy_texture(m_target);
            m_device->destroy_texture(m_surface);
        }
    }

    core::Result<void> start(rhi::Device& device, const FileReader& read_file) override {
        m_device = &device;
        const auto shader = [&](std::string_view stage_name,
                                rhi::ShaderStage stage) -> core::Result<rhi::ShaderHandle> {
            const auto code = read_file(std::format("assets:/shaders/benchmark_shading.{}{}",
                                                    stage_name, device.shader_file_suffix()));
            if (!code.has_value()) {
                return code.error();
            }
            return device.create_shader(stage, code.value());
        };
        const auto vertex = shader("vert", rhi::ShaderStage::Vertex);
        if (!vertex.has_value()) {
            return vertex.error();
        }
        m_vertex = vertex.value();
        const auto fragment = shader("frag", rhi::ShaderStage::Fragment);
        if (!fragment.has_value()) {
            return fragment.error();
        }
        m_fragment = fragment.value();

        constexpr std::array k_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(Corner, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(Corner, uv)},
        };
        const auto pipeline = device.create_pipeline(rhi::PipelineDesc{
            .vertex_shader = m_vertex,
            .fragment_shader = m_fragment,
            .vertex_stride = sizeof(Corner),
            .attributes = k_attributes,
            // Blended, as phone GPUs skip opaque pixels that later ones cover.
            .blend = rhi::BlendMode::PremultipliedAlpha,
            .depth_test = false,
            .cull = rhi::CullMode::None,
            .color_target = rhi::TextureFormat::Rgba8Unorm,
        });
        if (!pipeline.has_value()) {
            return pipeline.error();
        }
        m_pipeline = pipeline.value();

        const auto target = device.create_texture(
            rhi::TextureDesc{.width = k_target_size,
                             .height = k_target_size,
                             .format = rhi::TextureFormat::Rgba8Unorm,
                             .render_target = true},
            {});
        if (!target.has_value()) {
            return target.error();
        }
        m_target = target.value();

        // Bumps that repeat nowhere near each other, from a small generator.
        std::vector<std::uint8_t> texels(std::size_t{k_texture_size} * k_texture_size * 4);
        std::uint32_t state = 0x9e3779b9u;
        for (std::uint8_t& texel : texels) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            texel = static_cast<std::uint8_t>(state >> 24);
        }
        const auto surface = device.create_texture(
            rhi::TextureDesc{.width = k_texture_size,
                             .height = k_texture_size,
                             .format = rhi::TextureFormat::Rgba8Unorm,
                             .generate_mipmaps = true},
            std::as_bytes(std::span(texels)));
        if (!surface.has_value()) {
            return surface.error();
        }
        m_surface = surface.value();
        return {};
    }

    void record(rhi::CommandList& commands, double seconds_since_last) override {
        if (m_finished) {
            return;
        }
        ++m_frames;
        if (m_frames > k_most_frames) {
            finish(std::nullopt);
            return;
        }
        if (!m_untimed) {
            // Times that miss work which makes frames this late are no times either.
            const bool suffering =
                m_drawing && m_layers > 1 && seconds_since_last > k_suffering_seconds;
            m_late_frames = suffering ? m_late_frames + 1 : 0;
            m_untimed = (m_frames > k_frames_without_times && !m_any_time) ||
                        m_late_frames >= k_late_frames_to_believe;
            if (m_untimed) {
                m_drawing = false;
            }
        }
        if (m_untimed && seconds_since_last > 0.0) {
            frame_came(seconds_since_last);
            if (m_finished) {
                return;
            }
        }
        if (!m_drawing) {
            return;
        }
        commands.begin_render_pass(rhi::RenderTargets{.color = m_target,
                                                      .clear_color = rhi::ClearColor{},
                                                      .clear_depth = std::nullopt});
        commands.bind_pipeline(m_pipeline);
        commands.bind_texture(m_surface);
        for (std::uint32_t layer = 0; layer < m_layers; ++layer) {
            commands.draw_vertices(std::as_bytes(std::span(k_triangle)),
                                   static_cast<std::uint32_t>(k_triangle.size()));
        }
        commands.end_render_pass();
    }

    void frame_measured(double gpu_seconds) override {
        m_any_time = true;
        if (m_finished || m_untimed || ++m_times_seen <= k_frames_to_wait ||
            ++m_times_since_change <= k_times_to_skip) {
            return;
        }
        m_times.push_back(gpu_seconds);
        if (m_times.size() < k_times_to_keep) {
            return;
        }
        std::ranges::nth_element(m_times, m_times.begin() + k_times_to_keep / 2);
        const double median = m_times[k_times_to_keep / 2];
        m_times.clear();
        m_times_since_change = 0;
        if (!m_drawing) {
            m_plain_seconds = median;
            m_drawing = true;
            return;
        }
        compare(median - m_plain_seconds);
    }

    bool finished() const override {
        return m_finished;
    }

    std::optional<Score> score() const override {
        return m_score;
    }

    std::string_view workload() const override {
        return k_workload;
    }

private:
    // The time since the last frame, on a device that gives no others.
    void frame_came(double seconds) {
        if (++m_intervals <= k_intervals_to_skip) {
            return;
        }
        m_interval_sum += seconds;
        if (m_intervals < k_intervals_to_skip + k_intervals_to_keep) {
            return;
        }
        const double mean = m_interval_sum / k_intervals_to_keep;
        m_intervals = 0;
        m_interval_sum = 0.0;
        if (!m_drawing) {
            m_plain_seconds = mean;
            m_drawing = true;
            m_layers = 2;
            return;
        }
        // Once frames wait for the GPU, each further layer delays them by what it costs.
        if (m_late_layers > 0 && mean > m_late_seconds) {
            const double extra_megapixels = (m_layers - m_late_layers) * k_target_megapixels;
            finish(Score{.ms_per_megapixel = static_cast<float>((mean - m_late_seconds) * 1000.0 /
                                                                extra_megapixels)});
            return;
        }
        if (m_late_layers == 0 && mean > m_plain_seconds + k_clearly_later_seconds) {
            m_late_layers = m_layers;
            m_late_seconds = mean;
        }
        if (m_layers >= k_most_layers) {
            // So fast that the screen still sets the pace.
            finish(std::nullopt);
            return;
        }
        m_layers = std::min(m_layers + (m_layers + 1) / 2, k_most_layers);
    }

    void compare(double extra_seconds) {
        if (extra_seconds < k_enough_seconds && m_layers < k_most_layers) {
            // More, by as much as this says is missing, but carefully: a small difference is
            // mostly noise.
            const double missing = k_wanted_seconds / std::max(extra_seconds, 1.0e-6);
            const double growth = std::clamp(missing, 2.0, 8.0);
            m_layers = std::min(static_cast<std::uint32_t>(std::lround(m_layers * growth)),
                                k_most_layers);
            return;
        }
        if (extra_seconds < k_least_seconds) {
            finish(std::nullopt);
            return;
        }
        const double cost = extra_seconds * 1000.0 /
                            (static_cast<double>(m_layers) * k_target_megapixels);
        m_best = std::min(m_best.value_or(cost), cost);
        if (++m_compared >= k_comparisons) {
            finish(Score{.ms_per_megapixel = static_cast<float>(*m_best)});
            return;
        }
        // The game's own frames may have changed meanwhile.
        m_drawing = false;
    }

    void finish(std::optional<Score> score) {
        m_finished = true;
        m_score = score;
        if (score.has_value()) {
            DREAM_LOG_INFO("The GPU takes {:.3f} ms to shade a million pixels of the benchmark "
                           "'{}', measured over {} frames with {} layers",
                           score->ms_per_megapixel, k_workload, m_frames, m_layers);
        } else {
            DREAM_LOG_INFO("The GPU could not be measured: {}",
                           m_untimed ? "it gives no times, and frames never waited for it"
                                     : "its times don't show the work");
        }
    }

    rhi::Device* m_device = nullptr;
    rhi::ShaderHandle m_vertex;
    rhi::ShaderHandle m_fragment;
    rhi::PipelineHandle m_pipeline;
    rhi::TextureHandle m_target;
    rhi::TextureHandle m_surface;

    // Whether frames get the drawing now, and how many times over.
    bool m_drawing = false;
    std::uint32_t m_layers = 1;
    int m_frames = 0;
    bool m_any_time = false;
    // Whether the device gives no times worth anything, so the time between frames is used.
    bool m_untimed = false;
    int m_late_frames = 0;
    int m_times_seen = 0;
    int m_times_since_change = 0;
    std::vector<double> m_times;
    double m_plain_seconds = 0.0;
    int m_compared = 0;
    std::optional<double> m_best;
    // For a device without times: the intervals seen at this much work, and the first amount that
    // made frames late, with how long they then took.
    int m_intervals = 0;
    double m_interval_sum = 0.0;
    std::uint32_t m_late_layers = 0;
    double m_late_seconds = 0.0;
    bool m_finished = false;
    std::optional<Score> m_score;
};

core::Result<std::unique_ptr<Benchmark>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Benchmark>{std::make_unique<ShadingBenchmark>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_benchmark_shading(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Benchmark>{.name = "shading", .create = &create});
}

} // namespace dream::modules
