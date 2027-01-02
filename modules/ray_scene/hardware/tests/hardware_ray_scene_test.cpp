#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/module_registry.h"
#include "dream/ray_scene/ray_scene.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_ray_scene_hardware(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::ray_scene;
using renderer::tests::FakeDevice;
using renderer::tests::FakeDeviceState;

namespace {

core::Result<std::unique_ptr<RayScene>> make(std::string_view settings = "") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_ray_scene_hardware(registry).has_value());
    const std::vector<std::string> preference{"hardware"};
    auto created = registry.create<RayScene>(preference, core::Config::parse(settings).value());
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

struct Scene {
    FakeDeviceState state;
    FakeDevice device{state};
    std::unique_ptr<RayScene> scene;

    explicit Scene(std::string_view settings = "") {
        state.traces_rays = true;
        scene = make(settings).value();
        REQUIRE(scene->start(device).has_value());
    }

    std::vector<std::uint8_t> build(const std::vector<Solid>& solids) {
        std::vector<std::uint8_t> included(solids.size(), 7);
        rhi::CommandList* const commands = device.begin_frame().value();
        built = scene->build(*commands, solids, included);
        REQUIRE(device.end_frame().has_value());
        return included;
    }

    bool built = false;
};

Solid solid(std::uint32_t buffer, std::uint32_t count = 36, core::Vec3 at = {}) {
    return Solid{.vertices = {.index = buffer, .generation = 1},
                 .vertex_stride = 56,
                 .indices = {.index = buffer, .generation = 1},
                 .index_count = count,
                 .to_world = core::translation(at)};
}

using Included = std::vector<std::uint8_t>;

} // namespace

TEST_CASE("The ray scene needs a device that traces rays") {
    FakeDeviceState state;
    FakeDevice device{state};
    const auto scene = make().value();
    CHECK_FALSE(scene->start(device).has_value());
    // Asked all the same, it has no scene.
    Included included(1, 1);
    const std::vector solids{solid(1)};
    CHECK_FALSE(scene->build(*device.begin_frame().value(), solids, included));
    CHECK(included == Included{0});
}

TEST_CASE("The ray scene builds each mesh once, and says where each is in every frame") {
    Scene scene;
    const std::vector solids{solid(1), solid(1, 36, {2.0f, 3.0f, 4.0f}), solid(2)};
    CHECK(scene.build(solids) == Included{1, 1, 1});
    CHECK(scene.built);
    REQUIRE(scene.state.ray_meshes.size() == 2);
    CHECK(scene.state.ray_meshes[0].vertex_stride == 56);
    REQUIRE(scene.state.ray_scenes.back().size() == 3);
    const rhi::RayInstance& moved = scene.state.ray_scenes.back()[1];
    CHECK(moved.mesh == scene.state.ray_scenes.back()[0].mesh);
    CHECK(moved.to_world == std::array<float, 12>{1, 0, 0, 2, 0, 1, 0, 3, 0, 0, 1, 4});

    CHECK(scene.build(solids) == Included{1, 1, 1});
    CHECK(scene.state.ray_meshes.size() == 2);
    CHECK(scene.state.ray_scenes.size() == 2);
}

TEST_CASE("The ray scene passes on what shaders read where rays hit (ADR 0202)") {
    Scene scene;
    Solid leaf = solid(1);
    leaf.mask = 2;
    leaf.has_holes = true;
    leaf.textures[1] = {.index = 9, .generation = 1};
    leaf.values[11] = 0.5f;
    Solid walker = solid(2);
    walker.changes = true;
    CHECK(scene.build({leaf, walker}) == Included{1, 1});
    REQUIRE(scene.state.ray_meshes.size() == 2);
    CHECK_FALSE(scene.state.ray_meshes[0].changes);
    CHECK(scene.state.ray_meshes[1].changes);
    const rhi::RayInstance& passed = scene.state.ray_scenes.back()[0];
    CHECK(passed.mask == 2);
    CHECK(passed.has_holes);
    CHECK(passed.textures[1].index == 9);
    CHECK(passed.values[11] == 0.5f);
    CHECK_FALSE(scene.state.ray_scenes.back()[1].has_holes);
}

TEST_CASE("The ray scene builds only so many triangles in a frame, and one mesh at least") {
    Scene scene("[ray_scene]\ntriangles_per_frame = 20\n");
    // 100 triangles, then 12 and 8.
    const std::vector solids{solid(1, 300), solid(2, 36), solid(3, 24)};
    CHECK(scene.build(solids) == Included{1, 0, 0});
    CHECK(scene.build(solids) == Included{1, 1, 1});
}

TEST_CASE("The ray scene forgets the meshes that no frame has had for a while") {
    Scene scene;
    CHECK(scene.build({solid(1), solid(2)}) == Included{1, 1});
    for (int frame = 0; frame < 119; ++frame) {
        CHECK(scene.build({solid(1)}) == Included{1});
    }
    CHECK(scene.state.ray_meshes_destroyed == 0);
    scene.build({solid(1)});
    CHECK(scene.state.ray_meshes_destroyed == 1);
    // And makes it again when it comes back.
    CHECK(scene.build({solid(1), solid(2)}) == Included{1, 1});
    CHECK(scene.state.ray_meshes.size() == 3);
    scene.scene.reset();
    CHECK(scene.state.ray_meshes_destroyed == 3);
}

TEST_CASE("The ray scene leaves out what the device can't build, and asks only once") {
    Scene scene;
    CHECK(scene.build({solid(1, 35), solid(2)}) == Included{0, 1});
    CHECK(scene.build({solid(1, 35), solid(2)}) == Included{0, 1});
    CHECK(scene.state.ray_meshes.size() == 1);
    CHECK(scene.state.ray_scenes.back().size() == 1);
}

TEST_CASE("Nothing is in the ray scene of a frame that has none") {
    Scene scene;
    scene.state.refuse_ray_scenes = true;
    CHECK(scene.build({solid(1)}) == Included{0});
    CHECK_FALSE(scene.built);
}

TEST_CASE("The ray scene refuses settings that make no sense") {
    CHECK_FALSE(make("[ray_scene]\ntriangles_per_frame = 0\n").has_value());
}
