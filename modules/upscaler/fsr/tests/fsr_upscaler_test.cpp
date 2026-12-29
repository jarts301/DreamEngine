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
[[nodiscard]] core::Result<void> register_upscaler_fsr(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::upscaler;
using namespace dream::renderer::tests;

namespace {

core::Result<std::unique_ptr<Upscaler>> make(std::string_view settings) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_upscaler_fsr(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"fsr"};
    auto created = registry.create<Upscaler>(preference, config);
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

core::Result<std::vector<std::byte>> any_file(std::string_view /*path*/) {
    return std::vector<std::byte>(4);
}

constexpr Picture k_picture{.color = {.index = 77, .generation = 1}, .size = {640, 360}};

} // namespace

TEST_CASE("fsr enlarges into a texture as large as the window, then sharpens onto it") {
    FakeDeviceState state;
    FakeDevice device(state);
    const auto upscaler = make("").value();
    REQUIRE(upscaler->start(device).has_value());
    REQUIRE(upscaler->load_shaders(any_file).has_value());
    REQUIRE(state.pipelines.size() == 3);
    CHECK(state.pipelines[0].color_target == rhi::TextureFormat::Rgba8Unorm);
    CHECK_FALSE(state.pipelines[1].color_target.has_value());
    CHECK(state.pipelines[2].color_target == rhi::TextureFormat::Rgba8Srgb);

    rhi::CommandList& commands = *device.begin_frame().value();
    state.calls.clear();
    REQUIRE(upscaler->upscale(commands, k_picture, {1280, 720}));
    CHECK(std::ranges::count(state.calls, "texture 1280x720") == 1);
    CHECK(std::ranges::count(state.calls, "render_targets") == 1);
    CHECK(std::ranges::count(state.calls, "pipeline 0") == 1);
    // Its texture is kept while the window keeps its size.
    REQUIRE(upscaler->upscale(commands, k_picture, {1280, 720}));
    CHECK(std::ranges::count(state.calls, "texture 1280x720") == 1);

    state.calls.clear();
    upscaler->draw(commands, std::nullopt);
    upscaler->draw(commands, rhi::TextureFormat::Rgba8Srgb);
    CHECK(std::ranges::count(state.calls, "pipeline 1") == 1);
    CHECK(std::ranges::count(state.calls, "pipeline 2") == 1);
}

TEST_CASE("fsr leaves the picture alone when it can't draw it") {
    FakeDeviceState state;
    FakeDevice device(state);
    const auto upscaler = make("").value();
    REQUIRE(upscaler->start(device).has_value());
    rhi::CommandList& commands = *device.begin_frame().value();
    // No shaders yet.
    CHECK_FALSE(upscaler->upscale(commands, k_picture, {1280, 720}));
    REQUIRE(upscaler->load_shaders(any_file).has_value());
    // A minimized window.
    CHECK_FALSE(upscaler->upscale(commands, k_picture, {0, 0}));
    CHECK(upscaler->upscale(commands, k_picture, {1280, 720}));

    // A failed reload keeps what it had.
    state.refuse_pipelines = true;
    CHECK_FALSE(upscaler->load_shaders(any_file).has_value());
    CHECK(upscaler->upscale(commands, k_picture, {1280, 720}));
}

TEST_CASE("fsr's sharpness is from 0 to 1") {
    CHECK(make("[upscaler]\nsharpness = 0\n").has_value());
    CHECK(make("[upscaler]\nsharpness = 0.5\n").value()->describe() ==
          "AMD FSR 1, sharpened by 0.5");
    CHECK_FALSE(make("[upscaler]\nsharpness = 1.5\n").has_value());
    CHECK_FALSE(make("[upscaler]\nsharpness = \"much\"\n").has_value());
}
