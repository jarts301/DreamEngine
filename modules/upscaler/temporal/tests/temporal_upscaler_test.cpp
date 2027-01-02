#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/upscaler/upscaler.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_upscaler_temporal(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::upscaler;
using namespace dream::renderer::tests;

namespace {

core::Result<std::unique_ptr<Upscaler>> make(std::string_view settings) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_upscaler_temporal(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"temporal"};
    auto created = registry.create<Upscaler>(preference, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

core::Result<std::vector<std::byte>> any_file(std::string_view /*path*/) {
    return std::vector<std::byte>(4);
}

Scene a_scene() {
    return Scene{.color = {.index = 77, .generation = 1},
                 .depth = {.index = 78, .generation = 1},
                 .motion = {.index = 79, .generation = 1},
                 .size = {640, 360},
                 .jitter = {0.25f, -0.25f}};
}

const std::vector<rhi::TextureFormat> k_targets{rhi::TextureFormat::Rg11B10Float,
                                                rhi::TextureFormat::Rgba16Float};

} // namespace

TEST_CASE("temporal adds up frames in three passes, the last two at the window's size") {
    FakeDeviceState state;
    state.render_target_formats = k_targets;
    FakeDevice device(state);
    const auto upscaler = make("").value();
    REQUIRE(upscaler->start(device).has_value());
    // Nothing to do it with yet, so the renderer keeps its own anti-aliasing.
    CHECK_FALSE(upscaler->adds_up_frames());
    REQUIRE(upscaler->load_shaders(any_file).has_value());
    CHECK(upscaler->adds_up_frames());
    REQUIRE(state.pipelines.size() == 3);
    CHECK(state.pipelines[1].color_target == rhi::TextureFormat::Rgba16Float);
    CHECK(state.pipelines[2].color_target == rhi::TextureFormat::Rg11B10Float);

    rhi::CommandList& commands = *device.begin_frame().value();
    state.calls.clear();
    const rhi::TextureHandle first = upscaler->add_up(commands, a_scene(), {1280, 720});
    REQUIRE(first.is_valid());
    CHECK(std::ranges::count(state.calls, "texture 640x360") == 2);
    CHECK(std::ranges::count(state.calls, "texture 1280x720") == 3);
    CHECK(std::ranges::count(state.calls, "render_targets") == 3);

    // Its textures are kept while the sizes are.
    state.calls.clear();
    CHECK(upscaler->add_up(commands, a_scene(), {1280, 720}).is_valid());
    CHECK(std::ranges::count(state.calls, "texture 1280x720") == 0);
    CHECK(upscaler->add_up(commands, a_scene(), {1920, 1080}).is_valid());
    CHECK(std::ranges::count(state.calls, "texture 1920x1080") == 3);

    // One finished frame has nothing to add.
    CHECK_FALSE(upscaler->upscale(
        commands, Picture{.color = {.index = 77, .generation = 1}, .size = {640, 360}},
        {1280, 720}));
}

TEST_CASE("temporal reads the last frame only when there is one") {
    FakeDeviceState state;
    state.render_target_formats = k_targets;
    FakeDevice device(state);
    const auto upscaler = make("").value();
    REQUIRE(upscaler->start(device).has_value());
    REQUIRE(upscaler->load_shaders(any_file).has_value());
    rhi::CommandList& commands = *device.begin_frame().value();
    const auto reads = [&](const Scene& scene) {
        state.calls.clear();
        REQUIRE(upscaler->add_up(commands, scene, {1280, 720}).is_valid());
        return std::ranges::count_if(
            state.calls, [](const std::string& call) { return call.starts_with("bind_texture"); });
    };
    const auto first = reads(a_scene());
    CHECK(reads(a_scene()) == first + 2);
    Scene cut = a_scene();
    cut.starts_over = true;
    CHECK(reads(cut) == first);
    CHECK(reads(a_scene()) == first + 2);
}

TEST_CASE("temporal makes nothing of a scene it can't read, or without its shaders") {
    FakeDeviceState state;
    state.render_target_formats = k_targets;
    FakeDevice device(state);
    const auto upscaler = make("").value();
    REQUIRE(upscaler->start(device).has_value());
    rhi::CommandList& commands = *device.begin_frame().value();
    CHECK_FALSE(upscaler->add_up(commands, a_scene(), {1280, 720}).is_valid());
    REQUIRE(upscaler->load_shaders(any_file).has_value());
    CHECK_FALSE(upscaler->add_up(commands, a_scene(), {0, 0}).is_valid());
    Scene still = a_scene();
    still.motion = {};
    CHECK_FALSE(upscaler->add_up(commands, still, {1280, 720}).is_valid());

    // A failed reload keeps what it had.
    state.refuse_pipelines = true;
    CHECK_FALSE(upscaler->load_shaders(any_file).has_value());
    CHECK(upscaler->add_up(commands, a_scene(), {1280, 720}).is_valid());
}

TEST_CASE("temporal needs targets of half floats, and a sharpness from 0 to 1") {
    FakeDeviceState state;
    state.render_target_formats = {};
    FakeDevice device(state);
    CHECK_FALSE(make("").value()->start(device).has_value());
    CHECK(make("[upscaler]\nsharpness = 0\n").value()->describe() ==
          "adding up frames, sharpened by 0");
    CHECK_FALSE(make("[upscaler]\nsharpness = 1.5\n").has_value());
    CHECK_FALSE(make("[upscaler]\nsharpness = \"much\"\n").has_value());
}
