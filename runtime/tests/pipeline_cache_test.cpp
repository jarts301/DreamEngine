#include "pipeline_cache.h"

#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "fake_device.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

constexpr std::string_view k_on = "[app]\nmax_fps = 0\n[rhi]\npipeline_cache = true\n";

std::vector<std::byte> bytes_of(int value, std::size_t count) {
    return std::vector<std::byte>(count, static_cast<std::byte>(value));
}

class QuietGame final : public Game {
public:
    core::Result<void> on_start(App&) override {
        return {};
    }
    void on_update(App&, const core::FrameTime&) override {
        if (each_frame) {
            each_frame();
        }
    }
    void on_render(App&, rhi::CommandList&) override {}

    std::function<void()> each_frame;
};

struct CacheRun {
    FakeState state;
    FakeDeviceState device;
    QuietGame game;

    core::Result<void> go(std::string_view settings, std::deque<Step> script = {k_end_of_frame}) {
        const core::Config config = core::Config::parse(settings).value();
        state.script = std::move(script);
        App app(std::make_unique<FakePlatform>(state), config,
                std::make_unique<FakeDevice>(device));
        return app.run(game);
    }
};

const std::string k_file = "cache/pipelines.fake";

} // namespace

TEST_CASE("A kept file gives back what was packed, or nothing when it isn't whole") {
    const std::vector<std::byte> cache = bytes_of(7, 100);
    std::vector<std::byte> file = PipelineCache::pack(cache);
    const auto kept = PipelineCache::unpack(file);
    REQUIRE(kept.has_value());
    CHECK(std::vector<std::byte>(kept->begin(), kept->end()) == cache);

    CHECK_FALSE(PipelineCache::unpack({}).has_value());
    CHECK_FALSE(PipelineCache::unpack(std::span(file).first(file.size() - 1)).has_value());
    file.back() = std::byte{8};
    CHECK_FALSE(PipelineCache::unpack(file).has_value());
}

TEST_CASE("Pipelines are kept from one run to the next only where the project says so") {
    CacheRun run;
    run.device.pipeline_cache = bytes_of(1, 40);

    REQUIRE(run.go("[app]\nmax_fps = 0\n").has_value());
    CHECK_FALSE(run.device.given_cache.has_value());
    CHECK_FALSE(run.state.user_files.contains(k_file));

    REQUIRE(run.go(k_on).has_value());
    REQUIRE(run.device.given_cache.has_value());
    CHECK(run.device.given_cache->empty());
    CHECK(run.state.user_files.contains(k_file));

    REQUIRE(run.go(k_on).has_value());
    CHECK(run.device.given_cache == bytes_of(1, 40));

    CHECK_FALSE(run.go("[rhi]\npipeline_cache = 3\n").has_value());
}

TEST_CASE("A device that keeps no pipelines leaves no file") {
    CacheRun run;
    REQUIRE(run.go(k_on).has_value());
    CHECK_FALSE(run.state.user_files.contains(k_file));
}

TEST_CASE("A damaged file is left aside, and written again") {
    CacheRun run;
    run.device.pipeline_cache = bytes_of(1, 40);
    run.state.user_files[k_file] = bytes_of(9, 200);
    REQUIRE(run.go(k_on).has_value());
    REQUIRE(run.device.given_cache.has_value());
    CHECK(run.device.given_cache->empty());
    CHECK(PipelineCache::unpack(run.state.user_files[k_file]).has_value());
}

TEST_CASE("Pipelines are kept as the app goes to the background") {
    CacheRun run;
    run.device.pipeline_cache = bytes_of(1, 40);
    bool kept_while_running = false;
    run.game.each_frame = [&] { kept_while_running |= run.state.user_files.contains(k_file); };
    REQUIRE(run.go(k_on,
                   {k_end_of_frame, platform::AppPaused{}, platform::AppResumed{}, k_end_of_frame})
                .has_value());
    CHECK(kept_while_running);
}
