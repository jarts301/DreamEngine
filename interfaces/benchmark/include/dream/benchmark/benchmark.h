#pragma once

#include "dream/core/result.h"
#include "dream/rhi/rhi.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace dream::benchmark {

// How fast the GPU is: what it takes to draw a million pixels of the module's own work, in
// milliseconds. Less is faster. Only scores of the same workload compare.
struct Score {
    float ms_per_megapixel = 0.0f;
};

// Reads one of the game's files, such as "assets:/shaders/benchmark_shading.vert.spv".
using FileReader = std::function<core::Result<std::vector<std::byte>>(std::string_view path)>;

// Measures the GPU while the game runs (ADR 0105), for choosing how much it should draw. The work
// is spread over a second or two of the game's own frames, a few milliseconds in some of them, and
// is never shown.
class Benchmark {
public:
    static constexpr std::string_view k_module_interface = "benchmark";

    virtual ~Benchmark() = default;

    // Called once, before anything else, with the device it measures, which outlives it.
    [[nodiscard]] virtual core::Result<void> start(rhi::Device& device,
                                                   const FileReader& read_file) = 0;

    // Adds this frame's share of the work to the frame's commands, outside render passes. Called
    // once for each frame drawn until it has finished. `seconds_since_last` is the time since the
    // call before, all a module has to go by on a device that can't time its GPU, or 0 the first
    // time and after a pause.
    virtual void record(rhi::CommandList& commands, double seconds_since_last) = 0;

    // How long the GPU took over a finished frame, from rhi::Device::take_gpu_frame_seconds: each
    // frame's once, oldest first, a few frames late. Never called where the device can't tell.
    virtual void frame_measured(double gpu_seconds) = 0;

    [[nodiscard]] virtual bool finished() const = 0;

    // Nothing before it finishes, or when the GPU couldn't be measured.
    [[nodiscard]] virtual std::optional<Score> score() const = 0;

    // Names the work, so a score kept from an earlier run isn't compared with another's.
    [[nodiscard]] virtual std::string_view workload() const = 0;
};

} // namespace dream::benchmark
