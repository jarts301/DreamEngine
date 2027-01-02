#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "dream/runtime/graphics_quality.h"
#include "dream/runtime/renderer.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"

#include <doctest/doctest.h>

#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

struct BenchmarkState {
    int recorded = 0;
    std::vector<double> times;
    bool finished = false;
    std::optional<float> score;
    bool starts = true;
    bool destroyed = false;
};

class FakeBenchmark final : public benchmark::Benchmark {
public:
    explicit FakeBenchmark(BenchmarkState& state) : m_state(state) {}
    ~FakeBenchmark() override {
        m_state.destroyed = true;
    }
    core::Result<void> start(rhi::Device&, const benchmark::FileReader&) override {
        if (!m_state.starts) {
            return core::Error{core::ErrorCode::NotFound, "no shader"};
        }
        return {};
    }
    void record(rhi::CommandList&, double) override {
        ++m_state.recorded;
    }
    void frame_measured(double seconds) override {
        m_state.times.push_back(seconds);
    }
    bool finished() const override {
        return m_state.finished;
    }
    std::optional<benchmark::Score> score() const override {
        if (!m_state.score.has_value()) {
            return std::nullopt;
        }
        return benchmark::Score{.ms_per_megapixel = *m_state.score};
    }
    std::string_view workload() const override {
        return "fake-1";
    }

private:
    BenchmarkState& m_state;
};

std::vector<std::byte> bytes(std::string_view text) {
    const auto* const data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

// An app with a surface of one megapixel, whose renderer takes presets.
struct QualityFixture {
    FakeState platform;
    FakeDeviceState device;
    FakeRendererState drawn;
    BenchmarkState measuring;
    core::Config config;
    std::unique_ptr<App> app;
    Renderer renderer;
    GraphicsQuality quality;
    int changes = 0;
    std::optional<Subscription> listening;

    void make(std::string_view text = "") {
        config = core::Config::parse(text).value();
        device.gpu_name = "Fake \"GPU\" 9";
        drawn.takes_quality = true;
        platform.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        app = std::make_unique<App>(std::make_unique<FakePlatform>(platform), config,
                                    std::make_unique<FakeDevice>(device));
        REQUIRE(renderer.initialize(*app, std::make_unique<FakeRenderer>(drawn)).has_value());
        listening = app->events().subscribe<QualityChanged>(
            [this](const QualityChanged&) { ++changes; });
    }

    core::Result<void> start() {
        return quality.initialize(*app, renderer, std::make_unique<FakeBenchmark>(measuring));
    }

    // Runs `body` as a game's on_start, where the window has its size, then ends.
    void in_game(std::function<void()> body) {
        struct Once final : Game {
            std::function<void()> body;
            core::Result<void> on_start(App&) override {
                body();
                return {};
            }
            void on_update(App&, const core::FrameTime&) override {}
        } game;
        game.body = std::move(body);
        platform.script = {k_end_of_frame};
        REQUIRE(app->run(game).has_value());
    }

    // A frame as App runs one.
    void frame(double gpu_seconds) {
        app->events().flush();
        rhi::CommandList* const commands = app->device()->begin_frame().value();
        app->events().publish(FrameRecording{*commands});
        REQUIRE(app->device()->end_frame().has_value());
        app->events().publish(GpuFrameMeasured{gpu_seconds});
    }

    std::string saved() {
        const auto found = platform.user_files.find("settings/quality.toml");
        return found == platform.user_files.end()
                   ? std::string()
                   : std::string(reinterpret_cast<const char*>(found->second.data()),
                                 found->second.size());
    }
};

} // namespace

TEST_CASE("Graphics quality's saved settings read back as written") {
    GraphicsQuality::Saved saved{
        .chosen = QualityPreset::Medium,
        .measurement = GraphicsQuality::Measurement{
            .gpu = "Mali-G76", .workload = "shading-1", .ms_per_megapixel = 2.5f}};
    auto read = GraphicsQuality::parse(GraphicsQuality::format(saved));
    REQUIRE(read.has_value());
    CHECK(read.value() == saved);

    saved = {};
    read = GraphicsQuality::parse(GraphicsQuality::format(saved));
    REQUIRE(read.has_value());
    CHECK(read.value() == saved);

    CHECK_FALSE(GraphicsQuality::parse("preset = \"ultra\"").has_value());
    CHECK_FALSE(GraphicsQuality::parse("[measured]\nms_per_megapixel = \"fast\"").has_value());
}

TEST_CASE_FIXTURE(QualityFixture, "Graphics quality measures the GPU on a first run, then keeps it") {
    make();
    in_game([&] {
        REQUIRE(start().has_value());
        CHECK(quality.is_supported());
        CHECK(quality.is_measuring());
        CHECK_FALSE(quality.chosen().has_value());

        frame(0.004);
        frame(0.005);
        CHECK(measuring.recorded == 2);
        CHECK(measuring.times == std::vector{0.004, 0.005});

        // Very slow: only the low preset fits. It ends between frames, not in the one being recorded.
        measuring.finished = true;
        measuring.score = 1000.0f;
        frame(0.004);
        CHECK(quality.is_measuring());
        app->events().flush();
        CHECK_FALSE(quality.is_measuring());
        CHECK(measuring.destroyed);
        CHECK(quality.preset() == QualityPreset::Low);
        REQUIRE_FALSE(drawn.qualities.empty());
        CHECK(drawn.qualities.back() == quality.settings(QualityPreset::Low));
        CHECK(changes > 0);
        REQUIRE(quality.measurement().has_value());
        // Without the quotes, which the saved file couldn't hold.
        CHECK(quality.measurement()->gpu == "Fake GPU 9");
        CHECK(saved().find("preset = \"automatic\"") != std::string::npos);
        CHECK(saved().find("ms_per_megapixel = 1000.0") != std::string::npos);
    });

    // The next run knows.
    QualityFixture next;
    next.platform.user_files = platform.user_files;
    next.make();
    next.in_game([&] {
        REQUIRE(next.start().has_value());
        CHECK_FALSE(next.quality.is_measuring());
        CHECK(next.quality.preset() == QualityPreset::Low);
    });

    // On another GPU, the measurement says nothing.
    QualityFixture other;
    other.platform.user_files = platform.user_files;
    other.make();
    other.device.gpu_name = "Another GPU";
    REQUIRE(other.start().has_value());
    CHECK(other.quality.is_measuring());
}

TEST_CASE_FIXTURE(QualityFixture, "Automatic takes the best preset expected to fit the frame rate") {
    // A budget of 10 ms, and costs of 1, 2 and 4 of the benchmark's pixels for one drawn.
    make("[quality]\ntarget_fps = 100\n[quality.low]\ncost = 1\n[quality.medium]\ncost = 2\n"
         "[quality.high]\ncost = 4\n");
    platform.size = {1000, 1000};
    float ms = 0.0f;
    QualityPreset expected = QualityPreset::High;
    SUBCASE("fast") {
        ms = 2.0f;
        expected = QualityPreset::High;
    }
    SUBCASE("between") {
        ms = 4.0f;
        expected = QualityPreset::Medium;
    }
    SUBCASE("slow") {
        ms = 6.0f;
        expected = QualityPreset::Low;
    }
    platform.user_files["settings/quality.toml"] = bytes(std::format(
        "[measured]\ngpu = \"Fake GPU 9\"\nworkload = \"fake-1\"\nms_per_megapixel = {:.1f}\n",
        ms));
    in_game([&] {
        REQUIRE(start().has_value());
        CHECK(quality.preset() == expected);
        CHECK(quality.expected_frame_ms(QualityPreset::Medium).value() ==
              doctest::Approx(ms * 2.0f));
    });
}

TEST_CASE_FIXTURE(QualityFixture, "The player's choice of quality wins, and is kept") {
    make();
    in_game([&] {
        REQUIRE(start().has_value());
        quality.choose(QualityPreset::Medium);
        CHECK(quality.preset() == QualityPreset::Medium);
        CHECK(quality.chosen() == QualityPreset::Medium);
        CHECK(drawn.qualities.back() == quality.settings(QualityPreset::Medium));
        CHECK(saved().find("preset = \"medium\"") != std::string::npos);

        // A measurement ending later doesn't change it, but is kept for Automatic.
        measuring.finished = true;
        measuring.score = 1000.0f;
        frame(0.004);
        app->events().flush();
        CHECK(quality.preset() == QualityPreset::Medium);
        quality.choose(std::nullopt);
        CHECK(quality.preset() == QualityPreset::Low);
    });

    // A run that starts with a choice has nothing to measure.
    QualityFixture next;
    next.platform.user_files["settings/quality.toml"] = bytes("preset = \"high\"");
    next.make();
    REQUIRE(next.start().has_value());
    CHECK_FALSE(next.quality.is_measuring());
    CHECK(next.quality.preset() == QualityPreset::High);
}

TEST_CASE_FIXTURE(QualityFixture, "Graphics quality goes by memory when the GPU can't be measured") {
    make();
    SUBCASE("the benchmark doesn't start") {
        measuring.starts = false;
        REQUIRE(start().has_value());
        CHECK_FALSE(quality.is_measuring());
    }
    SUBCASE("it ends without a score") {
        REQUIRE(start().has_value());
        measuring.finished = true;
        frame(0.0);
        app->events().flush();
        CHECK_FALSE(quality.is_measuring());
    }
    SUBCASE("no benchmark") {
        REQUIRE(quality.initialize(*app, renderer, nullptr).has_value());
    }
    CHECK_FALSE(quality.measurement().has_value());
    // This test runs on computers, not phones, for which medium or high is expected.
    CHECK(quality.preset() != QualityPreset::Low);
}

TEST_CASE_FIXTURE(QualityFixture, "The project sets the first run's quality and what presets do") {
    SUBCASE("a preset, without keeping anything") {
        platform.user_files["settings/quality.toml"] = bytes("preset = \"high\"");
        make("[quality]\npreset = \"low\"\nkeep = false\n[quality.low]\nrender_scale = 0.5\n"
             "max_shadow_resolution = 256\nbloom = true\n"
             "[quality.medium]\nscreen_reflections = false\n");
        REQUIRE(start().has_value());
        CHECK_FALSE(quality.is_measuring());
        CHECK(quality.preset() == QualityPreset::Low);
        CHECK(quality.settings(QualityPreset::Low).render_scale == doctest::Approx(0.5f));
        CHECK(quality.settings(QualityPreset::Low).max_shadow_resolution == 256);
        CHECK(quality.settings(QualityPreset::Low).bloom);
        CHECK_FALSE(quality.settings(QualityPreset::Low).screen_reflections);
        CHECK_FALSE(quality.settings(QualityPreset::Low).ray_traced_shadows);
        CHECK_FALSE(quality.settings(QualityPreset::Low).ray_traced_reflections);
        CHECK_FALSE(quality.settings(QualityPreset::Low).ray_traced_light);
        CHECK(quality.settings(QualityPreset::Medium).ray_traced_light);
        CHECK_FALSE(quality.settings(QualityPreset::Low).frame_generation);
        CHECK(quality.settings(QualityPreset::Medium).frame_generation);
        CHECK(quality.settings(QualityPreset::Medium).ray_traced_shadows);
        CHECK_FALSE(quality.settings(QualityPreset::Medium).screen_reflections);
        CHECK(quality.settings(QualityPreset::High).screen_reflections);
        quality.choose(QualityPreset::Medium);
        CHECK(saved() == "preset = \"high\"");
    }
    SUBCASE("settings that don't read") {
        std::string text;
        SUBCASE("preset") {
            text = "[quality]\npreset = \"best\"";
        }
        SUBCASE("rate") {
            text = "[quality]\ntarget_fps = 0";
        }
        SUBCASE("scale") {
            text = "[quality.low]\nrender_scale = 2.0";
        }
        SUBCASE("samples") {
            text = "[quality.medium]\nmax_shadow_samples = 5";
        }
        SUBCASE("bloom") {
            text = "[quality.low]\nbloom = 1";
        }
        make(text);
        CHECK_FALSE(start().has_value());
    }
    SUBCASE("a damaged file is ignored") {
        platform.user_files["settings/quality.toml"] = bytes("preset = 7");
        make();
        REQUIRE(start().has_value());
        CHECK_FALSE(quality.chosen().has_value());
    }
}

TEST_CASE_FIXTURE(QualityFixture, "High draws the project's settings in full") {
    make();
    REQUIRE(start().has_value());
    CHECK(quality.settings(QualityPreset::High) == dream::renderer::Quality{});
}
