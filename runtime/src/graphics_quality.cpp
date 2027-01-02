#include "dream/runtime/graphics_quality.h"

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/process_stats.h"
#include "dream/platform/event.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/virtual_file_system.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <chrono>
#include <format>
#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
constexpr bool k_phone = true;
#else
constexpr bool k_phone = false;
#endif

constexpr std::uint64_t k_gigabyte = 1024ULL * 1024 * 1024;

core::Error setting_error(std::string_view key, std::string_view what) {
    return core::Error{core::ErrorCode::InvalidArgument,
                       std::format("Setting '{}' must be {}", key, what)};
}

// The setting `key`, over what `value` holds already.
core::Result<void> read_number(const core::Config& config, const std::string& key, float least,
                               float most, float& value) {
    if (!config.contains(key)) {
        return {};
    }
    const std::optional<double> number = config.get_float(key);
    if (!number.has_value() || !(*number >= least && *number <= most)) {
        return setting_error(key, std::format("a number from {} to {}", least, most));
    }
    value = static_cast<float>(*number);
    return {};
}

core::Result<void> read_count(const core::Config& config, const std::string& key,
                              std::uint32_t least, std::uint32_t most, std::uint32_t& value) {
    if (!config.contains(key)) {
        return {};
    }
    const std::optional<std::int64_t> number = config.get_int(key);
    if (!number.has_value() || *number < least || *number > most) {
        return setting_error(key, std::format("a whole number from {} to {}", least, most));
    }
    value = static_cast<std::uint32_t>(*number);
    return {};
}

core::Result<void> read_flag(const core::Config& config, const std::string& key, bool& value) {
    if (!config.contains(key)) {
        return {};
    }
    const std::optional<bool> flag = config.get_bool(key);
    if (!flag.has_value()) {
        return setting_error(key, "true or false");
    }
    value = *flag;
    return {};
}

// "automatic" or a preset's name.
core::Result<std::optional<QualityPreset>> read_choice(const core::Config& config,
                                                       std::string_view key) {
    if (!config.contains(key)) {
        return std::optional<QualityPreset>{};
    }
    const std::optional<std::string_view> name = config.get_string(key);
    if (name == "automatic") {
        return std::optional<QualityPreset>{};
    }
    const std::optional<QualityPreset> preset = parse_quality_preset(name.value_or(""));
    if (!preset.has_value()) {
        return setting_error(key, "\"automatic\", \"low\", \"medium\" or \"high\"");
    }
    return preset;
}

// A driver's name for its GPU, without what a quoted string in the saved file couldn't hold.
std::string plain(std::string_view name) {
    std::string text(name);
    std::erase_if(text, [](char c) {
        return c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
    });
    return text;
}

// A phone this small runs out of memory before its GPU is too slow.
bool has_little_memory() {
    const std::optional<core::SystemMemory> memory = core::system_memory();
    return k_phone && memory.has_value() && memory->total_physical_bytes < 4 * k_gigabyte * 9 / 10;
}

} // namespace

std::string_view to_string(QualityPreset preset) noexcept {
    switch (preset) {
    case QualityPreset::Low:
        return "low";
    case QualityPreset::Medium:
        return "medium";
    case QualityPreset::High:
        return "high";
    }
    return "high";
}

std::optional<QualityPreset> parse_quality_preset(std::string_view name) noexcept {
    for (const QualityPreset preset : k_quality_presets) {
        if (name == to_string(preset)) {
            return preset;
        }
    }
    return std::nullopt;
}

GraphicsQuality::~GraphicsQuality() {
    // First, so no event reaches what is partly gone.
    m_recording.reset();
    m_measured.reset();
    m_flushed.reset();
    m_resized.reset();
}

core::Result<GraphicsQuality::Saved> GraphicsQuality::parse(std::string_view text) {
    const core::Result<core::Config> read = core::Config::parse(text);
    if (!read.has_value()) {
        return read.error();
    }
    const core::Config& config = read.value();
    Saved saved;
    const core::Result<std::optional<QualityPreset>> chosen = read_choice(config, "preset");
    if (!chosen.has_value()) {
        return chosen.error();
    }
    saved.chosen = chosen.value();
    if (config.contains("measured.ms_per_megapixel")) {
        Measurement measurement;
        if (const core::Result<void> number = read_number(config, "measured.ms_per_megapixel", 0.0f,
                                                          1.0e6f, measurement.ms_per_megapixel);
            !number.has_value()) {
            return number.error();
        }
        measurement.gpu = std::string(config.get_string("measured.gpu").value_or(""));
        measurement.workload = std::string(config.get_string("measured.workload").value_or(""));
        saved.measurement = std::move(measurement);
    }
    return saved;
}

std::string GraphicsQuality::format(const Saved& saved) {
    std::string text = std::format("# The player's graphics quality (ADR 0105).\npreset = \"{}\"\n",
                                   saved.chosen.has_value() ? to_string(*saved.chosen)
                                                            : std::string_view("automatic"));
    if (saved.measurement.has_value()) {
        text += std::format("\n# How fast the GPU was found to be, for \"automatic\".\n[measured]\n"
                            "gpu = \"{}\"\nworkload = \"{}\"\nms_per_megapixel = {:.5f}\n",
                            saved.measurement->gpu, saved.measurement->workload,
                            saved.measurement->ms_per_megapixel);
    }
    return text;
}

core::Result<void> GraphicsQuality::read_presets(const core::Config& config) {
    // ADR 0105 has what these do for the frame time, and how the costs were measured: for a game
    // with sunlight, shadows and a few lights, about half those of the quality sample.
    m_presets[static_cast<std::size_t>(QualityPreset::Low)] = {
        .quality = {.render_scale = 0.6f,
                    .max_shadow_resolution = 512,
                    .max_shadow_cascades = 2,
                    .max_shadow_samples = 1,
                    .max_shadowed_lights = 0,
                    .bloom = false,
                    .soft_particles = false,
                    .ambient_occlusion = false,
                    .volumetric_fog = false,
                    .screen_reflections = false,
                    .ray_traced_shadows = false,
                    .ray_traced_reflections = false,
                    .ray_traced_light = false,
                    .frame_generation = false,
                    .lod_error_scale = 2.0f,
                    .crowd_reach_scale = 0.5f},
        .cost = 0.6f};
    m_presets[static_cast<std::size_t>(QualityPreset::Medium)] = {
        .quality = {.render_scale = 0.8f,
                    .max_shadow_resolution = 1024,
                    .max_shadow_cascades = 3,
                    .max_shadow_samples = 4,
                    .max_shadowed_lights = 4,
                    .lod_error_scale = 1.5f,
                    .crowd_reach_scale = 0.75f},
        .cost = 1.5f};
    m_presets[static_cast<std::size_t>(QualityPreset::High)] = {.quality = {}, .cost = 2.0f};

    for (const QualityPreset preset : k_quality_presets) {
        Preset& settings = m_presets[static_cast<std::size_t>(preset)];
        const auto key = [&](std::string_view name) {
            return std::format("quality.{}.{}", to_string(preset), name);
        };
        renderer::Quality& quality = settings.quality;
        for (const core::Result<void>& read :
             {read_number(config, key("render_scale"), 0.25f, 1.0f, quality.render_scale),
              read_count(config, key("max_shadow_resolution"), 0, 8192,
                         quality.max_shadow_resolution),
              read_count(config, key("max_shadow_cascades"), 1, 4, quality.max_shadow_cascades),
              read_count(config, key("max_shadow_samples"), 1, 9, quality.max_shadow_samples),
              read_count(config, key("max_shadowed_lights"), 0, 64, quality.max_shadowed_lights),
              read_flag(config, key("bloom"), quality.bloom),
              read_flag(config, key("soft_particles"), quality.soft_particles),
              read_flag(config, key("ambient_occlusion"), quality.ambient_occlusion),
              read_flag(config, key("temporal_anti_aliasing"), quality.temporal_anti_aliasing),
              read_flag(config, key("volumetric_fog"), quality.volumetric_fog),
              read_flag(config, key("screen_reflections"), quality.screen_reflections),
              read_flag(config, key("ray_traced_shadows"), quality.ray_traced_shadows),
              read_flag(config, key("ray_traced_reflections"), quality.ray_traced_reflections),
              read_flag(config, key("ray_traced_light"), quality.ray_traced_light),
              read_flag(config, key("frame_generation"), quality.frame_generation),
              read_number(config, key("lod_error_scale"), 0.0f, 100.0f, quality.lod_error_scale),
              read_number(config, key("crowd_reach_scale"), 0.0f, 100.0f,
                          quality.crowd_reach_scale),
              read_number(config, key("cost"), 0.0f, 1000.0f, settings.cost)}) {
            if (!read.has_value()) {
                return read;
            }
        }
        if (const std::uint32_t samples = quality.max_shadow_samples;
            samples != 1 && samples != 4 && samples != 9) {
            return setting_error(key("max_shadow_samples"), "1, 4 or 9");
        }
    }
    return {};
}

core::Result<void> GraphicsQuality::initialize(App& app, Renderer& renderer) {
    if (const core::Result<void> started = start(app, renderer); !started.has_value()) {
        return started;
    }
    if (!m_chosen.has_value() && !m_measurement.has_value()) {
        measure();
    }
    return {};
}

core::Result<void> GraphicsQuality::initialize(App& app, Renderer& renderer,
                                               std::unique_ptr<benchmark::Benchmark> benchmark) {
    if (const core::Result<void> started = start(app, renderer); !started.has_value()) {
        return started;
    }
    if (benchmark != nullptr && !m_chosen.has_value() && !m_measurement.has_value()) {
        start_measuring(std::move(benchmark));
    }
    return {};
}

core::Result<void> GraphicsQuality::start(App& app, Renderer& renderer) {
    if (renderer.backend() == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Graphics quality needs an initialized renderer"};
    }
    m_app = &app;
    m_renderer = &renderer;
    const core::Config& config = app.config();
    if (const core::Result<void> read = read_presets(config); !read.has_value()) {
        return read;
    }
    for (const core::Result<void>& read :
         {read_number(config, "quality.target_fps", 1.0f, 1000.0f, m_target_fps),
          read_flag(config, "quality.keep", m_keep)}) {
        if (!read.has_value()) {
            return read;
        }
    }
    const core::Result<std::optional<QualityPreset>> project =
        read_choice(config, "quality.preset");
    if (!project.has_value()) {
        return project.error();
    }
    m_chosen = project.value();

    if (m_keep) {
        if (const auto file = app.files().read(k_settings_path); file.has_value()) {
            core::Result<Saved> saved = parse(std::string_view(
                reinterpret_cast<const char*>(file.value().data()), file.value().size()));
            if (saved.has_value()) {
                m_chosen = saved.value().chosen;
                m_measurement = std::move(saved.value().measurement);
            } else {
                DREAM_LOG_WARNING("Ignoring the saved graphics quality: {}",
                                  saved.error().message);
            }
        }
    }
    // Another GPU's, such as after changing the graphics card or the graphics API.
    if (m_measurement.has_value() && app.device() != nullptr &&
        m_measurement->gpu != plain(app.device()->gpu_name())) {
        m_measurement.reset();
    }

    m_resized = app.events().subscribe<platform::SurfaceResized>(
        [this](const platform::SurfaceResized&) { update(); });
    update();
    return {};
}

void GraphicsQuality::choose(std::optional<QualityPreset> preset) {
    if (m_app == nullptr) {
        return;
    }
    m_chosen = preset;
    if (!preset.has_value() && !m_measurement.has_value() && !m_tried) {
        measure();
    }
    update();
    save();
}

void GraphicsQuality::measure() {
    // Nothing to choose between with a renderer that draws every preset alike.
    if (m_app == nullptr || !m_supported || is_measuring() || m_app->device() == nullptr ||
        !m_app->has_module<benchmark::Benchmark>()) {
        return;
    }
    m_tried = true;
    core::Result<std::unique_ptr<benchmark::Benchmark>> created =
        m_app->create_module<benchmark::Benchmark>();
    if (!created.has_value()) {
        DREAM_LOG_WARNING("No benchmark, so the quality goes by memory: {}",
                          created.error().message);
        return;
    }
    start_measuring(std::move(created).value());
}

void GraphicsQuality::start_measuring(std::unique_ptr<benchmark::Benchmark> benchmark) {
    if (m_app->device() == nullptr) {
        return;
    }
    m_tried = true;
    if (const core::Result<void> started = benchmark->start(
            *m_app->device(), [app = m_app](std::string_view path) { return app->files().read(path); });
        !started.has_value()) {
        DREAM_LOG_WARNING("The GPU can't be measured, so the quality goes by memory: {}",
                          started.error().message);
        return;
    }
    m_benchmark = std::move(benchmark);
    // Long past, so the first frame counts as none.
    m_last_frame = {};

    // Its textures can't go while a frame is being recorded, so it ends between frames.
    struct MeasuringEnded {};
    m_recording = m_app->events().subscribe<FrameRecording>([this](const FrameRecording& frame) {
        if (m_benchmark == nullptr) {
            return;
        }
        const core::TimePoint now = core::now();
        const double seconds = std::chrono::duration<double>(now - m_last_frame).count();
        m_last_frame = now;
        // Longer is no frame's time, but the app's in the background.
        constexpr double k_longest_frame = 1.0;
        m_benchmark->record(frame.commands, seconds < k_longest_frame ? seconds : 0.0);
        if (m_benchmark->finished()) {
            m_app->events().enqueue(MeasuringEnded{});
        }
    });
    m_measured = m_app->events().subscribe<GpuFrameMeasured>(
        [this](const GpuFrameMeasured& frame) {
            if (m_benchmark != nullptr) {
                m_benchmark->frame_measured(frame.seconds);
            }
        });
    m_flushed = m_app->events().subscribe<MeasuringEnded>(
        [this](const MeasuringEnded&) { finish_measuring(); });
}

void GraphicsQuality::finish_measuring() {
    if (m_benchmark == nullptr) {
        return;
    }
    if (const std::optional<benchmark::Score> score = m_benchmark->score()) {
        m_measurement = Measurement{.gpu = plain(m_app->device()->gpu_name()),
                                    .workload = std::string(m_benchmark->workload()),
                                    .ms_per_megapixel = score->ms_per_megapixel};
    }
    m_recording.reset();
    m_measured.reset();
    m_flushed.reset();
    m_benchmark.reset();
    update();
    save();
}

std::optional<float> GraphicsQuality::expected_frame_ms(QualityPreset preset) const {
    if (!m_measurement.has_value()) {
        return std::nullopt;
    }
    const platform::SurfaceSize size = m_app->surface_size();
    if (size.width == 0 || size.height == 0) {
        return std::nullopt;
    }
    const float megapixels =
        static_cast<float>(size.width) * static_cast<float>(size.height) / 1.0e6f;
    return m_measurement->ms_per_megapixel * megapixels *
           m_presets[static_cast<std::size_t>(preset)].cost;
}

QualityPreset GraphicsQuality::automatic() const {
    if (has_little_memory()) {
        return QualityPreset::Low;
    }
    if (!m_measurement.has_value()) {
        // Computers sold with less have GPUs to match.
        const std::optional<core::SystemMemory> memory = core::system_memory();
        const bool plenty =
            !memory.has_value() || memory->total_physical_bytes > 7 * k_gigabyte;
        return !k_phone && plenty ? QualityPreset::High : QualityPreset::Medium;
    }
    const float budget_ms = 1000.0f / m_target_fps;
    if (!expected_frame_ms(QualityPreset::High).has_value()) {
        // A minimized window draws nothing, so it says nothing either.
        return m_applied ? m_preset : QualityPreset::Medium;
    }
    for (const QualityPreset preset : {QualityPreset::High, QualityPreset::Medium}) {
        if (*expected_frame_ms(preset) <= budget_ms) {
            return preset;
        }
    }
    return QualityPreset::Low;
}

void GraphicsQuality::update() {
    const QualityPreset preset = m_chosen.value_or(automatic());
    const bool is_automatic = !m_chosen.has_value();
    if (m_applied && preset == m_preset && is_automatic == m_reported_automatic) {
        return;
    }
    if (!m_applied || preset != m_preset) {
        m_preset = preset;
        m_supported = m_renderer->backend()->set_quality(settings(preset));
        if (m_supported) {
            DREAM_LOG_INFO("Graphics quality: {}{}", to_string(preset),
                           !is_automatic                ? ", as chosen"
                           : m_measurement.has_value()  ? ", for how fast the GPU is"
                                                        : ", until the GPU is measured");
        }
    }
    m_applied = true;
    m_reported_automatic = is_automatic;
    m_app->events().publish(QualityChanged{.preset = preset, .automatic = is_automatic});
}

void GraphicsQuality::save() const {
    if (!m_keep) {
        return;
    }
    const std::string text = format(Saved{.chosen = m_chosen, .measurement = m_measurement});
    if (const core::Result<void> written =
            m_app->files().write(k_settings_path, std::as_bytes(std::span(text)));
        !written.has_value()) {
        DREAM_LOG_WARNING("Could not keep the graphics quality: {}", written.error().message);
    }
}

} // namespace dream::runtime
