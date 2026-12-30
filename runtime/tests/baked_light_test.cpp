#include "dream/runtime/baked_light.h"

#include "dream/core/math/half.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

constexpr std::size_t k_row_bytes = renderer::k_baked_width * renderer::k_baked_texel_bytes;

BakedLightAsset small_light() {
    std::vector<std::byte> texels(renderer::k_baked_point_rows * k_row_bytes);
    texels[5] = std::byte{42};
    return {.room = {.points = {2, 2, 3},
                     .picture = false,
                     .texels = std::make_shared<const std::vector<std::byte>>(std::move(texels))},
            .half_size = {3.0f, 1.5f, 2.0f},
            .inset = 0.15f,
            .eye = {0.5f, 0.0f, -0.5f}};
}

std::vector<std::byte> bytes_of(std::string_view text) {
    const auto bytes = std::as_bytes(std::span(text));
    return {bytes.begin(), bytes.end()};
}

struct Fixture {
    FakeState state;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;
    core::Config config;
    App app{std::make_unique<FakePlatform>(state), config,
            std::make_unique<FakeDevice>(device_state)};
    Renderer renderer;

    Fixture() {
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        renderer_state.draws_baked_light = true;
        REQUIRE(
            renderer.initialize(app, std::make_unique<FakeRenderer>(renderer_state)).has_value());
    }

    std::unique_ptr<World> load(std::string_view settings) {
        state.assets["scenes/room.toml"] = bytes_of(
            "[entities.eye.transform]\nposition = [0.0, 0.0, 5.0]\n[entities.eye.camera]\n"
            "[entities.room.transform]\nposition = [1.0, 2.0, 0.0]\nrotation = [0.0, 90.0, 0.0]\n"
            "scale = [2.0, 3.0, 4.0]\n[entities.room.baked_light]\n" +
            std::string(settings));
        auto world = app.scenes().load("assets:/scenes/room.toml");
        if (!world.has_value()) {
            error = world.error().message;
            return nullptr;
        }
        world.value()->update_transforms();
        return std::move(world).value();
    }

    void draw(const World& world) {
        rhi::CommandList* const commands = app.device()->begin_frame().value();
        renderer.render(world, *commands, {800, 600});
        REQUIRE(app.device()->end_frame().has_value());
    }

    std::string error;
};

} // namespace

TEST_CASE("Halves keep the floats they can hold") {
    for (const float value : {0.0f, 1.0f, -2.5f, 0.333251953125f, 65504.0f, 6.103515625e-05f,
                              5.9604644775390625e-08f}) {
        CHECK(core::from_half(core::to_half(value)) == value);
    }
    CHECK(core::from_half(core::to_half(1e9f)) == 65504.0f);
    CHECK(core::from_half(core::to_half(0.1f)) == Approx(0.1f).epsilon(0.001));
}

TEST_CASE("The levels of a room's picture lie side by side in one row of texels") {
    std::uint32_t right = 0;
    for (std::uint32_t level = 0; level < renderer::k_baked_picture_levels; ++level) {
        CHECK(renderer::baked_picture_left(level) == right);
        right += (renderer::k_baked_picture_width >> level) + 2;
    }
    CHECK(right <= renderer::k_baked_width);
    CHECK(renderer::baked_point_rows({2, 2, 16}) == 9);
    CHECK(renderer::baked_point_rows({5, 13, 1}) == 18);
}

TEST_CASE("A .light file gives back what was written") {
    const BakedLightAsset light = small_light();
    const std::vector<std::byte> file = write_baked_light(light);
    const core::Result<BakedLightAsset> read = read_baked_light(file);
    REQUIRE_MESSAGE(read.has_value(), read.error().message);
    CHECK(read.value().room.points == light.room.points);
    CHECK_FALSE(read.value().room.picture);
    CHECK(*read.value().room.texels == *light.room.texels);
    CHECK(read.value().half_size.z == 2.0f);
    CHECK(read.value().inset == 0.15f);
    CHECK(read.value().eye.x == 0.5f);
}

TEST_CASE("A .light file that isn't whole is refused") {
    const std::vector<std::byte> good = write_baked_light(small_light());
    const auto refused = [](std::vector<std::byte> file) {
        return !read_baked_light(file).has_value();
    };
    CHECK(refused({}));
    CHECK(refused({good.begin(), good.begin() + 40}));
    CHECK(refused({good.begin(), good.end() - 1}));
    const auto changed = [&](std::size_t at, int value) {
        std::vector<std::byte> file = good;
        file[at] = static_cast<std::byte>(value);
        return file;
    };
    CHECK(refused(changed(0, 'X')));
    CHECK(refused(changed(8, 2)));     // Its version.
    CHECK(refused(changed(12, 1)));    // One point across makes no grid.
    CHECK(refused(changed(14, 255)));  // Sixteen million of them.
    CHECK(refused(changed(24, 1)));    // A picture that isn't there.
    CHECK(refused(changed(31, 0xff))); // A size below 0, or none.
}

TEST_CASE_FIXTURE(Fixture, "A room without its file yet is drawn without its light") {
    const auto world = load("map = \"assets:/light/room.light\"\nsize = [6.0, 3.0, 4.0]\n");
    REQUIRE_MESSAGE(world != nullptr, error);
    const BakedLight& light = world->registry().get<BakedLight>(world->find("room"));
    CHECK(light.map == nullptr);
    CHECK(light.file == "assets:/light/room.light");
    CHECK(light.size.x == 6.0f);
    draw(*world);
    CHECK(renderer_state.frames.back().baked_light.empty());
}

TEST_CASE_FIXTURE(Fixture, "A room's light goes to the renderer once, and is let go of") {
    state.assets["light/room.light"] = write_baked_light(small_light());
    auto world = load("map = \"assets:/light/room.light\"\nbrightness = 0.5\nfade = 0.4\n");
    REQUIRE_MESSAGE(world != nullptr, error);
    draw(*world);
    draw(*world);
    REQUIRE(renderer_state.rooms.size() == 1);
    CHECK(renderer_state.rooms[0].points[2] == 3);
    REQUIRE(renderer_state.frames.back().baked_light.size() == 1);
    const renderer::BakedLight& drawn = renderer_state.frames.back().baked_light[0];
    CHECK(drawn.room == 1);
    CHECK(drawn.half_size.x == 3.0f);
    CHECK(drawn.brightness == 0.5f);
    CHECK(drawn.fade == 0.4f);
    // It turns and moves with its entity, without its scale: a meter along -Z is one along X here.
    const Vec3 inside = core::transform_point(drawn.to_room, Vec3{1.0f, 2.0f, -1.0f});
    CHECK(inside.x == Approx(1.0f));
    CHECK(inside.y == Approx(0.0f));
    CHECK(inside.z == Approx(0.0f));

    CHECK(renderer_state.unloaded_rooms.empty());
    world.reset();
    World empty;
    empty.registry().emplace<Camera>(empty.create_entity());
    empty.update_transforms();
    draw(empty);
    CHECK(renderer_state.unloaded_rooms == std::vector<renderer::BakedRoomId>{1});
}

TEST_CASE_FIXTURE(Fixture, "A renderer that draws no baked light isn't given any") {
    renderer_state.draws_baked_light = false;
    state.assets["light/room.light"] = write_baked_light(small_light());
    const auto world = load("map = \"assets:/light/room.light\"\n");
    REQUIRE_MESSAGE(world != nullptr, error);
    draw(*world);
    CHECK(renderer_state.rooms.empty());
    CHECK(renderer_state.frames.back().baked_light.empty());
}

TEST_CASE_FIXTURE(Fixture, "A baked_light that can't be is refused") {
    CHECK(load("size = [1.0, 1.0, 1.0]\n") == nullptr); // Without a map.
    const std::string map = "map = \"assets:/light/room.light\"\n";
    CHECK(load(map + "size = [0.0, 1.0, 1.0]\n") == nullptr);
    CHECK(load(map + "spacing = 0.0\n") == nullptr);
    CHECK(load(map + "fade = -1.0\n") == nullptr);
    CHECK(load(map + "color = 1.0\n") == nullptr);
    state.assets["light/room.light"] = std::vector<std::byte>(100);
    CHECK(load(map) == nullptr); // Not a .light file.
}
