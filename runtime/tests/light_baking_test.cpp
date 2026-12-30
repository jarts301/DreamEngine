#include "dream/runtime/light_baking.h"

#include "dream/core/math/half.h"
#include "dream/core/math/quaternion.h"
#include "dream/runtime/app.h"
#include "dream/runtime/environment.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"
#include "test_models.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

struct BakerState {
    std::vector<light_baker::Place> places;
    std::atomic<int> gathers{0};
    // Makes each part of the work slow.
    bool slow = false;
    bool fails = false;
};

// Light that says where it was asked for: each point's place, and slopes along the baker's axes.
class TellingPlace final : public light_baker::LitPlace {
public:
    explicit TellingPlace(BakerState& state) : m_state(state) {}
    void gather(std::span<const Vec3> points, const light_baker::Effort& effort,
                std::span<light_baker::Probe> probes) const override {
        ++m_state.gathers;
        if (m_state.slow) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        for (std::size_t index = 0; index < points.size(); ++index) {
            light_baker::Probe& probe = probes[index];
            probe.light = {points[index] + Vec3{10.0f, 10.0f, 10.0f}, Vec3{1.0f, 0.0f, 0.0f},
                           Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}};
            // The first point of all is inside of something.
            probe.buried =
                points[index].x < 0.0f && points[index].y < 0.0f && points[index].z < 0.0f ? 1.0f
                                                                                           : 0.0f;
            for (std::size_t texel = 0; texel < probe.distances.size(); ++texel) {
                probe.distances[texel] = {static_cast<float>(texel), effort.farthest};
            }
        }
    }
    void look(Vec3 /*from*/, std::span<const Vec3> directions, const light_baker::Effort&,
              std::span<Vec3> light) const override {
        for (std::size_t index = 0; index < light.size(); ++index) {
            light[index] = directions[index].y > 0.0f ? Vec3{2.0f, 2.0f, 2.0f} : Vec3{};
        }
    }

private:
    BakerState& m_state;
};

class TellingBaker final : public light_baker::LightBaker {
public:
    explicit TellingBaker(BakerState& state) : m_state(state) {}
    core::Result<std::unique_ptr<light_baker::LitPlace>> light(light_baker::Place place) override {
        if (m_state.fails) {
            return core::Error{core::ErrorCode::InvalidArgument, "it doesn't hold together"};
        }
        m_state.places.push_back(std::move(place));
        return std::unique_ptr<light_baker::LitPlace>{std::make_unique<TellingPlace>(m_state)};
    }

private:
    BakerState& m_state;
};

struct Fixture {
    FakeState state;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;
    core::Config config =
        core::Config::parse("[light_baking]\nrays = 16\npicture_rays = 1").value();
    App app{std::make_unique<FakePlatform>(state), config,
            std::make_unique<FakeDevice>(device_state)};
    Renderer renderer;
    BakerState baker;
    LightBaking baking;
    World world;
    AssetRef<ModelAsset> model;

    Fixture() {
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        state.assets["models/triangle.glb"] =
            make_glb(model_json(R"({"mesh":0})", k_attributes), triangle_binary());
        REQUIRE(
            renderer.initialize(app, std::make_unique<FakeRenderer>(renderer_state)).has_value());
        REQUIRE(baking.initialize(app, std::make_unique<TellingBaker>(baker)).has_value());
        auto loaded = app.assets().load<ModelAsset>("assets:/models/triangle.glb");
        REQUIRE(loaded.has_value());
        model = loaded.value();
    }

    Entity add_room(std::string file, bool reflections = false) {
        const Entity entity = world.create_entity();
        world.registry().emplace<BakedLight>(entity, BakedLight{.file = std::move(file),
                                                                .size = {2.0f, 2.0f, 4.0f},
                                                                .spacing = 2.0f,
                                                                .reflections = reflections});
        return entity;
    }
    Entity add_triangle(Vec3 at = {}) {
        const Entity entity = world.create_entity();
        world.registry().get<Transform>(entity).position = at;
        world.registry().emplace<MeshRenderer>(entity, model);
        return entity;
    }
    const BakedLightAsset& bake() {
        world.update_transforms();
        const core::Result<void> started = baking.start(world);
        REQUIRE_MESSAGE(started.has_value(), started.error().message);
        baking.wait();
        REQUIRE(baking.update(world));
        REQUIRE_FALSE(baking.made().empty());
        return *baking.made().front().light;
    }
    static std::array<float, 4> texel(const BakedLightAsset& light, std::size_t x, std::size_t y) {
        std::array<std::uint16_t, 4> half{};
        std::memcpy(half.data(), light.room.texels->data() + (y * renderer::k_baked_width + x) * 8,
                    8);
        return {core::from_half(half[0]), core::from_half(half[1]), core::from_half(half[2]),
                core::from_half(half[3])};
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "A room gets its light, laid out as renderers read it") {
    const Entity room = add_room("assets:/light/room.light");
    const BakedLightAsset& light = bake();
    CHECK(light.room.points == std::array<std::uint32_t, 3>{2, 2, 3});
    CHECK(light.inset == Approx(0.15f));
    CHECK(light.room.texels->size() == std::size_t{9} * 512 * 8);
    CHECK(world.registry().get<BakedLight>(room).map.get() == &light);
    CHECK(baking.progress() == Approx(1.0f));
    CHECK_FALSE(baking.busy());

    // The second point is at X's other end, below and behind the middle.
    const std::array<float, 4> second = texel(light, 8, 8);
    CHECK(second[0] == Approx(10.85f).epsilon(0.001));
    CHECK(second[1] == Approx(9.15f).epsilon(0.001));
    CHECK(second[2] == Approx(8.15f).epsilon(0.001));
    CHECK(second[3] == 1.0f);
    CHECK(texel(light, 9, 8)[0] == 1.0f);
    CHECK(texel(light, 10, 8)[1] == 1.0f);
    CHECK(texel(light, 11, 8)[2] == 1.0f);

    // The first is inside of something, so it has the light of the three beside it and hardly
    // counts.
    const std::array<float, 4> first = texel(light, 0, 8);
    CHECK(first[0] == Approx((10.85f + 9.15f + 9.15f) / 3.0f).epsilon(0.001));
    CHECK(first[3] < 0.01f);

    // Distances, six by six, with the ones across each edge around them.
    CHECK(texel(light, 1, 1)[0] == 0.0f);
    CHECK(texel(light, 6, 1)[0] == 5.0f);
    CHECK(texel(light, 1, 2)[0] == 6.0f);
    CHECK(texel(light, 1, 0)[0] == 5.0f);
    CHECK(texel(light, 0, 1)[0] == 30.0f);
    CHECK(texel(light, 0, 0)[0] == 35.0f);
    CHECK(texel(light, 7, 7)[0] == 0.0f);
}

TEST_CASE_FIXTURE(Fixture, "A room's picture has its levels side by side") {
    add_room("assets:/light/room.light", true);
    const BakedLightAsset& light = bake();
    CHECK(light.room.picture);
    CHECK(light.room.texels->size() == std::size_t{130 + 9} * 512 * 8);
    CHECK(texel(light, 100, 10)[0] == 2.0f);
    CHECK(texel(light, 100, 120)[0] == 0.0f);
    // The next level starts with its edge.
    CHECK(texel(light, 258 + 64, 5)[0] == Approx(2.0f).epsilon(0.01));
    CHECK(texel(light, 258 + 64, 62)[0] < 0.05f);
    // The points follow.
    CHECK(texel(light, 8, 138)[0] == Approx(10.85f).epsilon(0.001));
}

TEST_CASE_FIXTURE(Fixture, "What stands still is in the light, and what moves isn't") {
    add_room("assets:/light/room.light");
    add_triangle({5.0f, 0.0f, 0.0f});
    world.registry().get<MeshRenderer>(add_triangle()).in_baked_light = false;
    world.registry().get<MeshRenderer>(add_triangle()).casts_shadows = false;
    world.registry().emplace<RigidBody3D>(add_triangle()).desc.motion =
        physics3d::MotionType::Dynamic;
    world.registry().emplace<RigidBody3D>(add_triangle({0.0f, 7.0f, 0.0f})).desc.motion =
        physics3d::MotionType::Static;
    // A mirrored one keeps its front.
    const Entity mirrored = add_triangle();
    world.registry().get<Transform>(mirrored).scale = {-1.0f, 1.0f, 1.0f};
    world.registry().get<MeshRenderer>(mirrored).tint = {0.5f, 1.0f, 1.0f, 1.0f};
    bake();

    REQUIRE(baker.places.size() == 1);
    const light_baker::Place& place = baker.places[0];
    REQUIRE(place.triangles.size() == 3);
    float farthest = 0.0f;
    for (const light_baker::Vertex& vertex : place.vertices) {
        farthest = std::max(farthest, vertex.position.x + vertex.position.y);
    }
    CHECK(farthest == Approx(8.0f));
    int half_red = 0;
    for (const light_baker::Triangle& triangle : place.triangles) {
        const Vec3 a = place.vertices[triangle.corners[0]].position;
        const Vec3 b = place.vertices[triangle.corners[1]].position;
        const Vec3 c = place.vertices[triangle.corners[2]].position;
        CHECK(core::cross(b - a, c - a).z > 0.0f);
        const Vec3 color = place.surfaces[triangle.surface].color;
        CHECK(color.y == Approx(0.25f));
        half_red += color.x == Approx(0.25f) ? 1 : 0;
    }
    CHECK(half_red == 1);
}

TEST_CASE_FIXTURE(Fixture, "Lamps, the sun and the sky light it, in the turned room's own axes") {
    const Entity room = add_room("assets:/light/room.light");
    // A quarter turn: the room's X is the world's -Z.
    world.registry().get<Transform>(room).rotation =
        core::quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, core::k_pi * 0.5f);
    const Entity lamp = world.create_entity();
    world.registry().get<Transform>(lamp).position = {0.0f, 1.0f, -3.0f};
    world.registry().emplace<SpotLight>(lamp,
                                        SpotLight{.color = {1.0f, 0.5f, 0.0f}, .intensity = 4.0f});
    world.registry().emplace<PointLight>(world.create_entity()).in_baked_light = false;
    world.registry().emplace<DirectionalLight>(
        world.create_entity(),
        DirectionalLight{.direction = {0.0f, 0.0f, 2.0f}, .intensity = 3.0f, .ambient = 0.2f});
    // Bright toward the world's -Z, which is the middle of the picture.
    HdrImage around{64, 32, std::vector<float>(std::size_t{64} * 32 * 3)};
    for (std::size_t y = 0; y < 32; ++y) {
        for (std::size_t x = 24; x < 40; ++x) {
            around.pixels[(y * 64 + x) * 3] = 5.0f;
        }
    }
    const rhi::TextureHandle texture =
        app.device()->create_texture({.width = 1, .height = 1}, std::vector<std::byte>(4)).value();
    world.registry().emplace<EnvironmentLight>(
        world.create_entity(),
        EnvironmentLight{.map = std::make_shared<const EnvironmentAsset>(
                             EnvironmentAsset{.radiance = GpuTexture(*app.device(), texture),
                                              .levels = 1,
                                              .surroundings = std::move(around)}),
                         .intensity = 2.0f});
    bake();

    const light_baker::Place& place = baker.places.at(0);
    REQUIRE(place.lamps.size() == 1);
    CHECK(place.lamps[0].position.x == Approx(3.0f));
    CHECK(place.lamps[0].position.y == Approx(1.0f));
    CHECK(place.lamps[0].light.y == Approx(2.0f));
    REQUIRE(place.lamps[0].direction.has_value());
    CHECK(place.lamps[0].direction->x == Approx(1.0f));
    REQUIRE(place.sun.has_value());
    CHECK(place.sun->to_sun.x == Approx(1.0f));
    CHECK(place.sun->light.x == Approx(3.0f));
    CHECK(place.around.x == Approx(0.2f));
    // +X is three quarters across.
    REQUIRE(place.sky.width == 64);
    CHECK(place.sky.texels[std::size_t{16} * 64 + 48].x == Approx(10.0f));
    CHECK(place.sky.texels[std::size_t{16} * 64 + 32].x == Approx(0.0f));
}

TEST_CASE_FIXTURE(Fixture, "Rooms turned alike share a place, and copies of a room its light") {
    const Entity first = add_room("assets:/light/room.light");
    const Entity copy = add_room("assets:/light/room.light");
    add_room("assets:/light/other.light");
    world.registry().get<Transform>(copy).position = {50.0f, 0.0f, 0.0f};
    bake();
    CHECK(baker.places.size() == 1);
    CHECK(baking.made().size() == 2);
    CHECK(world.registry().get<BakedLight>(first).map.get() ==
          world.registry().get<BakedLight>(copy).map.get());
}

TEST_CASE_FIXTURE(Fixture, "It can be stopped, and says what is wrong") {
    CHECK_FALSE(baking.start(world).has_value()); // No room.
    const Entity room = add_room("assets:/light/room.light");
    BakedLight& light = world.registry().get<BakedLight>(room);
    light.reflection_from = {5.0f, 0.0f, 0.0f};
    world.update_transforms();
    CHECK_FALSE(baking.start(world).has_value());
    light.reflection_from = {};
    light.spacing = 0.05f;
    CHECK_FALSE(baking.start(world).has_value()); // Too many points.

    light.spacing = 0.2f;
    baker.slow = true;
    REQUIRE(baking.start(world).has_value());
    CHECK(baking.busy());
    baking.stop();
    CHECK_FALSE(baking.busy());
    CHECK_FALSE(baking.update(world));
    CHECK(light.map == nullptr);

    baker.fails = true;
    REQUIRE(baking.start(world).has_value());
    baking.wait();
    CHECK_FALSE(baking.update(world));
    CHECK(baking.made().empty());
}

TEST_CASE_FIXTURE(Fixture, "It writes the files into the project's assets, and nowhere else") {
    const Entity room = add_room("assets:/light/room.light");
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / "dream_light_baking_test";
    std::filesystem::remove_all(folder);
    bake();
    const core::Result<std::size_t> saved = baking.save(folder);
    REQUIRE_MESSAGE(saved.has_value(), saved.error().message);
    CHECK(saved.value() == 1);
    CHECK(std::filesystem::file_size(folder / "light" / "room.light") == 56 + 9 * 512 * 8);

    for (const char* const bad : {"assets:/../room.light", "user:/room.light", "assets:/"}) {
        world.registry().get<BakedLight>(room).file = bad;
        bake();
        CHECK_FALSE(baking.save(folder).has_value());
    }
    std::filesystem::remove_all(folder);
}
