#include "dream/benchmark/benchmark.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_benchmark_shading(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::benchmark;
using namespace dream::benchmark::tests;

namespace {

// Frames on a GPU that takes `ms_per_megapixel` over the benchmark's pixels and `frame_ms` over
// the game's own, giving its times `late` frames after.
struct Gpu {
    double ms_per_megapixel = 1.0;
    double frame_ms = 4.0;
    std::size_t late = 3;
    bool gives_times = true;
    // Some drivers answer, but always the same.
    std::optional<double> stuck_seconds;

    FakeDevice device;
    std::unique_ptr<Benchmark> measuring;
    std::deque<double> times;
    int frames = 0;
    double longest_extra_ms = 0.0;
    double interval = 0.0;
    int late_frames = 0;

    void start() {
        core::ModuleRegistry registry;
        REQUIRE(modules::register_benchmark_shading(registry).has_value());
        const std::vector<std::string> preference{"shading"};
        auto created = registry.create<Benchmark>(preference, core::Config::parse("").value());
        REQUIRE(created.has_value());
        measuring = std::move(created.value().instance);
        REQUIRE(measuring
                    ->start(device,
                            [](std::string_view) { return std::vector<std::byte>(4); })
                    .has_value());
    }

    void run() {
        while (!measuring->finished() && frames < 2000) {
            ++frames;
            device.draws = 0;
            measuring->record(*device.begin_frame().value(), interval);
            const double extra = device.draws * 512.0 * 512.0 / 1.0e6 * ms_per_megapixel;
            longest_extra_ms = std::max(longest_extra_ms, extra);
            // The game's frames vary a little.
            const double varied = frame_ms + 0.1 * (frames % 3);
            times.push_back((varied + extra) / 1000.0);
            // A frame waits for the one before it on the GPU, and for the screen.
            interval = std::max(times.back(), 1.0 / 60.0);
            late_frames += interval > 0.08 ? 1 : 0;
            if (gives_times && times.size() > late) {
                measuring->frame_measured(stuck_seconds.value_or(times.front()));
                times.pop_front();
            }
        }
    }
};

} // namespace

TEST_CASE("The benchmark measures slow and fast GPUs without long frames") {
    for (const double speed : {0.02, 0.3, 2.0, 12.0}) {
        CAPTURE(speed);
        Gpu gpu{.ms_per_megapixel = speed};
        gpu.start();
        gpu.run();
        REQUIRE(gpu.measuring->finished());
        REQUIRE(gpu.measuring->score().has_value());
        CHECK(gpu.measuring->score()->ms_per_megapixel == doctest::Approx(speed).epsilon(0.1));
        // A few seconds at 60 frames a second, and no frame that a player would notice.
        CHECK(gpu.frames < 240);
        CHECK(gpu.longest_extra_ms < 6.0);
    }
}

TEST_CASE("The benchmark draws nothing more once it has finished") {
    Gpu gpu;
    gpu.start();
    gpu.run();
    REQUIRE(gpu.measuring->finished());
    gpu.device.draws = 0;
    gpu.measuring->record(*gpu.device.begin_frame().value(), 0.016);
    CHECK(gpu.device.draws == 0);
}

TEST_CASE("The benchmark goes by the time between frames on a device that gives no others") {
    for (const double speed : {1.0, 5.0, 15.0}) {
        for (const double frame_ms : {4.0, 27.0}) {
            CAPTURE(speed);
            CAPTURE(frame_ms);
            Gpu gpu{.ms_per_megapixel = speed, .frame_ms = frame_ms, .gives_times = false};
            gpu.start();
            gpu.run();
            REQUIRE(gpu.measuring->finished());
            REQUIRE(gpu.measuring->score().has_value());
            CHECK(gpu.measuring->score()->ms_per_megapixel == doctest::Approx(speed).epsilon(0.1));
            CHECK(gpu.frames < 320);
            // Slower frames, but no freeze.
            CHECK(gpu.longest_extra_ms < 60.0);
        }
    }
}

TEST_CASE("The benchmark doesn't believe times that miss its work while frames suffer") {
    Gpu gpu{.ms_per_megapixel = 2.5, .stuck_seconds = 4.294967295};
    gpu.start();
    gpu.run();
    REQUIRE(gpu.measuring->score().has_value());
    CHECK(gpu.measuring->score()->ms_per_megapixel == doctest::Approx(2.5f).epsilon(0.1));
    // A few frames went too far before it noticed, not seconds of them.
    CHECK(gpu.late_frames < 12);
}

TEST_CASE("The benchmark gives up without times when frames never wait for the GPU") {
    Gpu gpu{.ms_per_megapixel = 0.01, .gives_times = false};
    gpu.start();
    gpu.run();
    CHECK(gpu.measuring->finished());
    CHECK_FALSE(gpu.measuring->score().has_value());
}

TEST_CASE("The benchmark gives up when the GPU's times don't show its work") {
    Gpu gpu{.ms_per_megapixel = 0.0};
    gpu.start();
    gpu.run();
    CHECK(gpu.measuring->finished());
    CHECK_FALSE(gpu.measuring->score().has_value());
}
