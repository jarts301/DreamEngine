#pragma once

#include "dream/benchmark/benchmark.h"
#include "dream/core/clock.h"
#include "dream/core/result.h"
#include "dream/renderer/scene_renderer.h"
#include "dream/runtime/event_bus.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace dream::core {
class Config;
}

namespace dream::runtime {

class App;
class Renderer;

enum class QualityPreset : std::uint8_t { Low, Medium, High };

inline constexpr std::array<QualityPreset, 3> k_quality_presets{
    QualityPreset::Low, QualityPreset::Medium, QualityPreset::High};

// "low", "medium" or "high", as dream.toml and the saved settings name them.
[[nodiscard]] std::string_view to_string(QualityPreset preset) noexcept;
[[nodiscard]] std::optional<QualityPreset> parse_quality_preset(std::string_view name) noexcept;

// Published on the App's event bus when another preset comes into use, or the player's choice
// changes, such as when the first run's measurement ends.
struct QualityChanged {
    QualityPreset preset = QualityPreset::High;
    // Whether the engine chose it, rather than the player.
    bool automatic = false;
};

// How much the renderer draws: one of three presets, chosen by the player or, until they do, by
// the engine from how fast the GPU is (ADR 0105).
//
//     m_renderer.initialize(app);
//     m_quality.initialize(app, m_renderer);        // In on_start: the last choice, or Automatic.
//     m_quality.choose(QualityPreset::Low);         // Takes effect at once, and is saved.
//     m_quality.choose(std::nullopt);               // Back to Automatic.
//
// High draws the project's [renderer] settings in full, and the others do less: a smaller scene
// stretched to the window, smaller shadow maps with fewer samples, and no bloom on Low. The project
// can change what each does, and how much its game asks of a GPU:
//
//     [quality]
//     preset = "automatic"  # What a first run uses. Or "low", "medium" or "high".
//     target_fps = 60       # The frame rate Automatic leaves room for.
//     keep = true           # Whether to read and keep the choice; screenshot checks don't.
//
//     [quality.low]
//     render_scale = 0.6            # See renderer::Quality, whose fields these are.
//     max_shadow_resolution = 512
//     max_shadow_cascades = 2
//     max_shadow_samples = 1
//     max_shadowed_lights = 0
//     bloom = false
//     soft_particles = false
//     ambient_occlusion = false     # Only 'forward_hd' has it, temporal_anti_aliasing
//     volumetric_fog = false        # and this, light in fog.
//     screen_reflections = false    # And this one,
//     ray_traced_shadows = false    # and these, where the graphics card traces rays.
//     ray_traced_reflections = false
//     ray_traced_light = false
//     lod_error_scale = 2.0
//     crowd_reach_scale = 0.5       # How far plants are drawn (ADR 0191).
//     cost = 0.6                    # What one of the window's pixels costs in this preset, in
//                                   # pixels of the benchmark; 1.5 for medium and 2 for high. More
//                                   # for a game that draws a lot.
//
// A game's own costs come from a device whose frames take longer than the benchmark's few
// milliseconds: the GPU's time for a frame in a preset, over the measurement's ms_per_megapixel
// and the window's megapixels.
//
// Automatic measures the GPU with the project's `benchmark` module during the first run's first
// seconds, while the game plays, and takes the best preset expected to fit the frame rate. The
// measurement is kept in user:/settings/quality.toml and made again only for another GPU. Without a
// module, or on a device that can't be measured, it goes by the machine's memory.
class GraphicsQuality {
public:
    static constexpr std::string_view k_settings_path = "user:/settings/quality.toml";

    GraphicsQuality() = default;
    ~GraphicsQuality();

    GraphicsQuality(const GraphicsQuality&) = delete;
    GraphicsQuality& operator=(const GraphicsQuality&) = delete;

    // Applies the player's choice, or the project's on a first run. `renderer` must be initialized
    // already, and it and `app` must outlive this object. A benchmark that doesn't start isn't a
    // failure; a setting that doesn't read is.
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer);

    // The same with a given benchmark module, or none, for tests.
    [[nodiscard]] core::Result<void> initialize(App& app, Renderer& renderer,
                                                std::unique_ptr<benchmark::Benchmark> benchmark);

    // Uses this preset from the next frame on, or with nothing the one that suits the GPU, and
    // keeps the choice for the next run. Call it outside on_render, as it may remake textures.
    void choose(std::optional<QualityPreset> preset);

    // What the player chose, or nothing for Automatic.
    [[nodiscard]] std::optional<QualityPreset> chosen() const noexcept {
        return m_chosen;
    }

    // The preset in use, whoever chose it.
    [[nodiscard]] QualityPreset preset() const noexcept {
        return m_preset;
    }

    // What a preset does in this project.
    [[nodiscard]] const renderer::Quality& settings(QualityPreset preset) const noexcept {
        return m_presets[static_cast<std::size_t>(preset)].quality;
    }

    // Whether the renderer module draws any differently for a preset: not the ones for 2D.
    [[nodiscard]] bool is_supported() const noexcept {
        return m_supported;
    }

    // Measures the GPU again, such as after the player changed the machine's power mode.
    void measure();

    // Whether the GPU is being measured now. Automatic may change the preset when it ends.
    [[nodiscard]] bool is_measuring() const noexcept {
        return m_benchmark != nullptr;
    }

    struct Measurement {
        // The GPU's name and the benchmark's, as a score holds only for them.
        std::string gpu;
        std::string workload;
        float ms_per_megapixel = 0.0f;

        friend bool operator==(const Measurement&, const Measurement&) = default;
    };

    // How fast the GPU is, once it has been measured, now or in an earlier run.
    [[nodiscard]] const std::optional<Measurement>& measurement() const noexcept {
        return m_measurement;
    }

    // How long the GPU is expected to take over a frame with a preset, in milliseconds. Nothing
    // before it has been measured, or while the window is minimized.
    [[nodiscard]] std::optional<float> expected_frame_ms(QualityPreset preset) const;

    // What is kept between runs.
    struct Saved {
        std::optional<QualityPreset> chosen;
        std::optional<Measurement> measurement;

        friend bool operator==(const Saved&, const Saved&) = default;
    };
    [[nodiscard]] static core::Result<Saved> parse(std::string_view text);
    [[nodiscard]] static std::string format(const Saved& saved);

private:
    struct Preset {
        renderer::Quality quality;
        float cost = 1.0f;
    };

    [[nodiscard]] core::Result<void> read_presets(const core::Config& config);
    [[nodiscard]] core::Result<void> start(App& app, Renderer& renderer);
    void start_measuring(std::unique_ptr<benchmark::Benchmark> benchmark);
    void finish_measuring();
    // The preset for this GPU and window.
    [[nodiscard]] QualityPreset automatic() const;
    // Puts the chosen preset, or the automatic one, into use.
    void update();
    void save() const;

    App* m_app = nullptr;
    Renderer* m_renderer = nullptr;
    std::array<Preset, k_quality_presets.size()> m_presets{};
    float m_target_fps = 60.0f;
    bool m_keep = true;
    bool m_supported = false;
    bool m_applied = false;
    std::optional<QualityPreset> m_chosen;
    QualityPreset m_preset = QualityPreset::High;
    bool m_reported_automatic = false;
    std::optional<Measurement> m_measurement;
    // Whether this run already tried, as some devices can't be measured.
    bool m_tried = false;
    // Null but while measuring.
    std::unique_ptr<benchmark::Benchmark> m_benchmark;
    core::TimePoint m_last_frame;
    std::optional<Subscription> m_recording;
    std::optional<Subscription> m_measured;
    std::optional<Subscription> m_flushed;
    std::optional<Subscription> m_resized;
};

} // namespace dream::runtime
