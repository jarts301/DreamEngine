#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/frame_generation/frame_generation.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_frame_generation_midway(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::frame_generation;
using namespace dream::renderer::tests;

namespace {

std::unique_ptr<FrameGenerator> make() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_frame_generation_midway(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"midway"};
    return std::move(registry.create<FrameGenerator>(preference, config).value().instance);
}

core::Result<std::vector<std::byte>> any_file(std::string_view /*path*/) {
    return std::vector<std::byte>(4);
}

Frame a_frame() {
    return Frame{.color = {.index = 76, .generation = 1},
                 .last_color = {.index = 77, .generation = 1},
                 .size = {1280, 720},
                 .depth = {.index = 78, .generation = 1},
                 .motion = {.index = 79, .generation = 1},
                 .scene_size = {640, 360}};
}

} // namespace

TEST_CASE("midway makes a picture from the second frame on") {
    FakeDeviceState state;
    state.render_target_formats = {rhi::TextureFormat::Rgba16Float};
    FakeDevice device(state);
    const auto generator = make();
    REQUIRE(generator->start(device).has_value());
    rhi::CommandList& commands = *device.begin_frame().value();
    // Nothing without its shaders.
    CHECK_FALSE(generator->generate(commands, a_frame()));
    REQUIRE(generator->load_shaders(any_file).has_value());
    REQUIRE(state.pipelines.size() == 4);
    CHECK_FALSE(state.pipelines[2].color_target.has_value());
    CHECK(state.pipelines[3].color_target == rhi::TextureFormat::Rgba8Srgb);

    state.calls.clear();
    CHECK_FALSE(generator->generate(commands, a_frame()));
    // Two looks at the scene's size, and squares of 9 pixels.
    CHECK(std::ranges::count(state.calls, "texture 640x360") == 2);
    CHECK(std::ranges::count(state.calls, "texture 72x40") == 1);
    CHECK(std::ranges::count(state.calls, "render_targets") == 1);

    state.calls.clear();
    CHECK(generator->generate(commands, a_frame()));
    CHECK(std::ranges::count(state.calls, "render_targets") == 2);
    state.calls.clear();
    generator->draw(commands, std::nullopt);
    CHECK(std::ranges::count(state.calls, "pipeline 2") == 1);
    generator->draw(commands, rhi::TextureFormat::Rgba8Srgb);
    CHECK(std::ranges::count(state.calls, "pipeline 3") == 1);
}

TEST_CASE("midway makes none across a cut, another size or a frame it can't read") {
    FakeDeviceState state;
    state.render_target_formats = {rhi::TextureFormat::Rgba16Float};
    FakeDevice device(state);
    const auto generator = make();
    REQUIRE(generator->start(device).has_value());
    REQUIRE(generator->load_shaders(any_file).has_value());
    rhi::CommandList& commands = *device.begin_frame().value();
    CHECK_FALSE(generator->generate(commands, a_frame()));
    CHECK(generator->generate(commands, a_frame()));

    Frame cut = a_frame();
    cut.starts_over = true;
    CHECK_FALSE(generator->generate(commands, cut));
    // Nothing to draw then.
    state.calls.clear();
    generator->draw(commands, std::nullopt);
    CHECK(state.calls.empty());
    CHECK(generator->generate(commands, a_frame()));

    Frame smaller = a_frame();
    smaller.scene_size = {320, 180};
    CHECK_FALSE(generator->generate(commands, smaller));
    CHECK(generator->generate(commands, smaller));

    Frame still = smaller;
    still.motion = {};
    CHECK_FALSE(generator->generate(commands, still));
    // The frame after it has no last one.
    CHECK_FALSE(generator->generate(commands, smaller));
    CHECK(generator->generate(commands, smaller));
}

TEST_CASE("midway needs targets of half floats, and keeps its shaders when a reload fails") {
    FakeDeviceState state;
    FakeDevice device(state);
    CHECK_FALSE(make()->start(device).has_value());

    state.render_target_formats = {rhi::TextureFormat::Rgba16Float};
    const auto generator = make();
    REQUIRE(generator->start(device).has_value());
    REQUIRE(generator->load_shaders(any_file).has_value());
    state.refuse_pipelines = true;
    CHECK_FALSE(generator->load_shaders(any_file).has_value());
    rhi::CommandList& commands = *device.begin_frame().value();
    CHECK_FALSE(generator->generate(commands, a_frame()));
    CHECK(generator->generate(commands, a_frame()));
}
