#include "dream/core/math/quaternion.h"
#include "dream/core/module_project.h"
#include "dream/core/module_registry.h"
#include "dream/runtime/renderer.h"

#include "dream/runtime/app.h"
#include "dream/runtime/screenshot.h"
#include "dream/runtime/sight.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"
#include "test_models.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

constexpr platform::SurfaceSize k_size{800, 600};

const core::Config k_config = core::Config::parse("[app]\nmax_fps = 0").value();

// Runs a Renderer inside a real App, with a renderer module that records what it is given.
struct RenderFixture {
    FakeState state;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;

    RenderFixture() {
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
    }

    // Calls `body` from inside a frame, with everything set up.
    template <typename Body> void in_frame(Body body) {
        struct TestGame final : Game {
            Renderer renderer;
            FakeRendererState* renderer_state = nullptr;
            Body* run = nullptr;
            core::Result<void> on_start(App& app) override {
                return renderer.initialize(app, std::make_unique<FakeRenderer>(*renderer_state));
            }
            void on_update(App&, const core::FrameTime&) override {}
            void on_render(App& app, rhi::CommandList& commands) override {
                (*run)(app, renderer, commands);
            }
        };

        state.script = {k_end_of_frame};
        App app(std::make_unique<FakePlatform>(state), k_config,
                std::make_unique<FakeDevice>(device_state));
        TestGame game;
        game.renderer_state = &renderer_state;
        game.run = &body;
        REQUIRE(app.run(game).has_value());
    }

    [[nodiscard]] const FakeFrame& last_frame() const {
        REQUIRE_FALSE(renderer_state.frames.empty());
        return renderer_state.frames.back();
    }
};

ModelAsset make_model(rhi::Device& device, std::uint32_t parts, bool textured) {
    ModelData data;
    data.vertices.resize(3);
    data.indices = {0, 1, 2};
    if (textured) {
        data.images.push_back(ImageData{.width = 1, .height = 1, .pixels = std::vector<std::byte>(4)});
    }
    data.materials.push_back(ModelMaterialData{.image = textured ? 0 : -1});
    for (std::uint32_t part = 0; part < parts; ++part) {
        data.parts.push_back(
            ModelPart{.first_index = part * 3, .index_count = 3, .material = 0, .bounds = {}});
    }
    return create_model_asset(device, data).value();
}

Entity add_model(App& app, World& world, std::uint32_t parts, bool textured) {
    const Entity entity = world.create_entity();
    world.registry().emplace<MeshRenderer>(
        entity, std::make_shared<const ModelAsset>(make_model(*app.device(), parts, textured)));
    return entity;
}

Entity add_camera(World& world) {
    const Entity entity = world.create_entity();
    world.registry().emplace<Camera>(entity);
    return entity;
}

// A game that only initializes a renderer, with the given module or the configured one.
struct StartOnly final : Game {
    Renderer renderer;
    std::unique_ptr<renderer::SceneRenderer> backend;
    core::Result<void> on_start(App& app) override {
        return backend != nullptr ? renderer.initialize(app, std::move(backend))
                                  : renderer.initialize(app);
    }
    void on_update(App&, const core::FrameTime&) override {}
};

// How often the upscaler below loaded its shaders.
int g_upscaler_loads = 0;

class CountingUpscaler final : public upscaler::Upscaler {
public:
    core::Result<void> start(rhi::Device&) override {
        return {};
    }
    core::Result<void> load_shaders(const upscaler::FileReader&) override {
        ++g_upscaler_loads;
        return {};
    }
    bool upscale(rhi::CommandList&, const upscaler::Picture&, platform::SurfaceSize) override {
        return false;
    }
    void draw(rhi::CommandList&, std::optional<rhi::TextureFormat>) override {}
    std::string_view describe() const override {
        return "counting";
    }
};

core::Result<void> register_counting_upscaler(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<upscaler::Upscaler>{
        .name = "counting",
        .create = [](const core::Config&) -> core::Result<std::unique_ptr<upscaler::Upscaler>> {
            return std::unique_ptr<upscaler::Upscaler>{std::make_unique<CountingUpscaler>()};
        },
    });
}

class NoClusters final : public mesh_clusterer::MeshClusterer {
public:
    core::Result<mesh_clusterer::Clusters> cluster(const mesh_clusterer::Request&) override {
        return mesh_clusterer::Clusters{};
    }
};

core::Result<void> register_counting_clusterer(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<mesh_clusterer::MeshClusterer>{
        .name = "counting",
        .create = [](const core::Config&)
            -> core::Result<std::unique_ptr<mesh_clusterer::MeshClusterer>> {
            return std::unique_ptr<mesh_clusterer::MeshClusterer>{std::make_unique<NoClusters>()};
        },
    });
}

} // namespace

TEST_CASE("fitted_vertical_fov leaves landscape alone and widens portrait") {
    const float fov = core::radians(60.0f);

    CHECK(fitted_vertical_fov(fov, 16.0f / 9.0f) == Approx(fov));
    CHECK(fitted_vertical_fov(fov, 1.0f) == Approx(fov));
    CHECK(fitted_vertical_fov(fov, 0.0f) == Approx(fov));

    // The horizontal view in portrait equals the vertical view in landscape.
    const float aspect = 0.5f;
    const float fitted = fitted_vertical_fov(fov, aspect);
    CHECK(fitted > fov);
    CHECK(std::tan(fitted * 0.5f) * aspect == Approx(std::tan(fov * 0.5f)));
}

TEST_CASE("camera_ray goes from the eye through the pixel, as the camera draws it") {
    World world;
    const platform::SurfaceSize size{800, 600};
    CHECK_FALSE(camera_ray(world, size, {400.0f, 300.0f}).has_value());

    const Entity entity = add_camera(world);
    world.registry().get<Transform>(entity).position = Vec3{0.0f, 2.0f, 10.0f};
    world.registry().get<Camera>(entity).target = Vec3{0.0f, 2.0f, 0.0f};
    world.update_transforms();
    CHECK_FALSE(camera_ray(world, platform::SurfaceSize{0, 0}, {0.0f, 0.0f}).has_value());

    const std::optional<CameraRay> middle = camera_ray(world, size, {400.0f, 300.0f});
    REQUIRE(middle.has_value());
    CHECK(middle->origin.y == Approx(2.0f));
    CHECK(middle->origin.z == Approx(10.0f));
    CHECK(middle->direction.x == Approx(0.0f).epsilon(1e-4));
    CHECK(middle->direction.y == Approx(0.0f).epsilon(1e-4));
    CHECK(middle->direction.z == Approx(-1.0f));

    // The top edge is half the vertical field of view up, and the right edge is to the right.
    const std::optional<CameraRay> top = camera_ray(world, size, {400.0f, 0.0f});
    REQUIRE(top.has_value());
    const float half_fov = core::radians(world.registry().get<Camera>(entity).vertical_fov_degrees) *
                           0.5f;
    CHECK(std::atan2(top->direction.y, -top->direction.z) == Approx(half_fov));
    const std::optional<CameraRay> right = camera_ray(world, size, {800.0f, 300.0f});
    REQUIRE(right.has_value());
    CHECK(right->direction.x > 0.5f);
    CHECK(core::length(right->direction) == Approx(1.0f));

    // Without a target, it looks along its own -Z.
    world.registry().get<Camera>(entity).target.reset();
    const std::optional<CameraRay> ahead = camera_ray(world, size, {400.0f, 300.0f});
    REQUIRE(ahead.has_value());
    CHECK(ahead->direction.z == Approx(-1.0f));
}

TEST_CASE("pick_model finds the nearest model's box that a ray meets") {
    FakeDeviceState device_state;
    FakeDevice device(device_state);
    // A card lying flat: 1 wide, 1.5 long and without thickness.
    ModelData data;
    data.vertices.resize(3);
    data.vertices[0].position = Vec3{-0.5f, 0.0f, -0.75f};
    data.vertices[1].position = Vec3{0.5f, 0.0f, -0.75f};
    data.vertices[2].position = Vec3{0.5f, 0.0f, 0.75f};
    data.indices = {0, 1, 2};
    data.materials.emplace_back();
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 3, .material = 0, .bounds = {}});
    const auto card = std::make_shared<const ModelAsset>(create_model_asset(device, data).value());

    World world;
    const auto add = [&](Vec3 position) {
        const Entity entity = world.create_entity();
        world.registry().emplace<MeshRenderer>(entity, card);
        world.registry().get<Transform>(entity).position = position;
        return entity;
    };
    const auto down_at = [&](float x, float z, const std::function<bool(Entity)>& pickable = {}) {
        world.update_transforms();
        return pick_model(world, CameraRay{{x, 10.0f, z}, {0.0f, -1.0f, 0.0f}}, pickable);
    };
    CHECK_FALSE(down_at(0.0f, 0.0f).has_value());

    const Entity low = add(Vec3{0.0f, 0.0f, 0.0f});
    const Entity high = add(Vec3{0.0f, 2.0f, 0.0f});
    std::optional<ModelHit> hit = down_at(0.4f, 0.7f);
    REQUIRE(hit.has_value());
    CHECK(hit->entity == high);
    CHECK(hit->distance == Approx(8.0f));
    CHECK(hit->point.y == Approx(2.0f));
    CHECK_FALSE(down_at(0.6f, 0.0f).has_value());
    CHECK_FALSE(down_at(0.0f, 0.8f).has_value());

    // Only those the game asks for.
    hit = down_at(0.4f, 0.7f, [&](Entity entity) { return entity == low; });
    REQUIRE(hit.has_value());
    CHECK(hit->entity == low);

    // A quarter turn swaps its sides, where a box around the turned card would be no different, and
    // an eighth of one leaves the box's corners empty.
    Transform& turned = world.registry().get<Transform>(high);
    turned.rotation = core::quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, core::radians(90.0f));
    CHECK(down_at(0.7f, 0.0f)->entity == high);
    turned.rotation = core::quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, core::radians(45.0f));
    turned.position.x = 5.0f;
    CHECK(down_at(5.0f, 0.0f)->entity == high);
    CHECK_FALSE(down_at(5.8f, 0.8f).has_value());
    CHECK_FALSE(down_at(4.2f, 0.8f).has_value());

    // Scaled, with distances still the world's.
    turned.rotation = core::Quat{};
    turned.scale = Vec3{4.0f, 4.0f, 4.0f};
    hit = down_at(6.9f, 2.9f);
    REQUIRE(hit.has_value());
    CHECK(hit->distance == Approx(8.0f));
    turned.scale = Vec3{0.0f, 0.0f, 0.0f};
    CHECK_FALSE(down_at(5.0f, 0.0f).has_value());

    // Behind the ray's start, nothing is met.
    world.update_transforms();
    CHECK_FALSE(pick_model(world, CameraRay{{0.0f, 10.0f, 0.0f}, {0.0f, 1.0f, 0.0f}}).has_value());
}

TEST_CASE("The camera with the highest priority draws the world") {
    World world;
    CHECK(active_camera(world) == k_no_entity);
    const Entity first = add_camera(world);
    const Entity second = add_camera(world);
    world.registry().get<Transform>(second).position = Vec3{0.0f, 0.0f, 5.0f};
    world.update_transforms();
    // Equal priorities: the first the registry gives, whichever that is, consistently.
    const Entity either = active_camera(world);
    CHECK((either == first || either == second));
    CHECK(active_camera(world) == either);

    const Entity other = either == first ? second : first;
    world.registry().get<Camera>(other).priority = 10;
    CHECK(active_camera(world) == other);
    const std::optional<CameraView> view = camera_view(world, platform::SurfaceSize{800, 600});
    REQUIRE(view.has_value());
    CHECK(view->eye.z == Approx(other == second ? 5.0f : 0.0f));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer starts its module and loads its shaders through the game's files") {
    in_frame([](App&, Renderer& renderer, rhi::CommandList&) {
        CHECK(renderer.backend() != nullptr);
    });
    CHECK(renderer_state.started);
    CHECK(renderer_state.shader_loads == 1);
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives only the clear color and interface without a camera") {
    std::uint32_t draws = 99;
    World world;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        add_model(app, world, 1, false);
        world.update_transforms();
        renderer.render(world, commands, k_size, rhi::ClearColor{0.1f, 0.2f, 0.3f, 1.0f});
        draws = renderer.last_draw_count();
        world.registry().clear();
    });

    CHECK(draws == 0);
    const FakeFrame& frame = last_frame();
    CHECK_FALSE(frame.view.has_value());
    CHECK(frame.meshes.empty());
    CHECK(frame.clear_color.g == Approx(0.2f));
    CHECK(frame.size == k_size);
    CHECK(frame.ui_layers.size() == static_cast<std::size_t>(UiLayer::Count));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives each part of each model") {
    std::uint32_t draws = 0;
    World world;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(world);
        const Entity first = add_model(app, world, 2, false);
        world.registry().get<MeshRenderer>(first).tint = core::Vec4{0.5f, 1.0f, 1.0f, 1.0f};
        world.registry().get<Transform>(first).position = Vec3{4.0f, 0.0f, 0.0f};
        add_model(app, world, 1, true);
        world.update_transforms();
        renderer.render(world, commands, k_size);
        draws = renderer.last_draw_count();
        world.registry().clear();
    });

    CHECK(draws == 3);
    const FakeFrame& frame = last_frame();
    REQUIRE(frame.meshes.size() == 3);
    // The order of the models doesn't matter, so they are found by what they are.
    const auto textured = std::ranges::count_if(
        frame.meshes, [](const renderer::MeshDraw& mesh) { return mesh.material.base_color_texture.is_valid(); });
    CHECK(textured == 1);
    const auto tinted = std::ranges::find_if(frame.meshes, [](const renderer::MeshDraw& mesh) {
        return mesh.first_index == 3;
    });
    REQUIRE(tinted != frame.meshes.end());
    CHECK(tinted->index_count == 3);
    CHECK(tinted->material.base_color.x == Approx(0.5f));
    CHECK(tinted->model.columns[3].x == Approx(4.0f));
    CHECK(tinted->vertices.is_valid());
    // Each part's box, which the renderer culls by, comes from the model's vertices. The test models
    // have indices for their first part only, so the others have nothing to put in a box.
    CHECK(std::ranges::count_if(frame.meshes, [](const renderer::MeshDraw& part) {
              return !part.bounds.empty();
          }) == 2);
    CHECK(tinted->bounds.empty());
    CHECK(tinted->indices.is_valid());
}

TEST_CASE_FIXTURE(RenderFixture,
                  "Renderer leaves out what its sight doesn't see, but for shadows") {
    // Sees the place behind z = 0 or not, as its opening is.
    class Doorway final : public visibility::Visibility {
    public:
        void set_places(std::vector<core::Aabb>, std::vector<visibility::Opening>) override {}
        void set_open(std::uint32_t, bool open) override {
            m_open = open;
        }
        void find(const visibility::View& view, std::span<visibility::SeenPlace> seen) override {
            const core::Frustum all = core::frustum_from(view.view_projection);
            seen[0] = {true, all};
            seen[1] = {m_open, all};
        }

    private:
        bool m_open = true;
    };
    World world;
    Sight sight;
    REQUIRE(sight.initialize(std::make_unique<Doorway>()).has_value());
    sight.set_places({{{-50, -50, 0}, {50, 50, 50}}, {{-50, -50, -50}, {50, 50, 0}}},
                     {visibility::Opening{0, 1, {}}});
    std::uint32_t hidden_open = 99;
    std::uint32_t hidden_shut = 0;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        const Entity camera = add_camera(world);
        world.registry().get<Transform>(camera).position = Vec3{0.0f, 0.0f, 10.0f};
        const auto place = [&](Entity entity, float z) {
            world.registry().get<Transform>(entity).position = Vec3{0.0f, 0.0f, z};
            return entity;
        };
        place(add_model(app, world, 1, false), 5.0f);
        place(add_model(app, world, 1, false), -5.0f);
        world.registry()
            .get<MeshRenderer>(place(add_model(app, world, 1, false), -6.0f))
            .casts_shadows = false;
        const Entity lamp = place(world.create_entity(), -5.0f);
        world.registry().emplace<PointLight>(lamp).range = 2.0f;
        const Entity near_lamp = place(world.create_entity(), -5.0f);
        world.registry().emplace<PointLight>(near_lamp).range = 6.0f;
        world.registry().emplace<Decal>(place(world.create_entity(), -5.0f));
        world.update_transforms();
        renderer.set_sight(&sight);
        renderer.render(world, commands, k_size);
        hidden_open = renderer.last_hidden_count();
        sight.set_open(0, false);
        renderer.render(world, commands, k_size);
        hidden_shut = renderer.last_hidden_count();
        renderer.set_sight(nullptr);
        world.registry().clear();
    });

    CHECK(hidden_open == 0);
    CHECK(hidden_shut == 4);
    REQUIRE(renderer_state.frames.size() >= 2);
    const FakeFrame& open = renderer_state.frames[renderer_state.frames.size() - 2];
    CHECK(open.meshes.size() == 3);
    CHECK(std::ranges::all_of(open.meshes, &renderer::MeshDraw::in_sight));
    CHECK(open.lights.size() == 2);
    CHECK(open.decals.size() == 1);
    const FakeFrame& shut = last_frame();
    // Still given, for the shadows.
    CHECK(shut.meshes.size() == 3);
    CHECK(std::ranges::count(shut.meshes, true, &renderer::MeshDraw::in_sight) == 1);
    // The light that reaches through the wall stays.
    CHECK(shut.lights.size() == 1);
    CHECK(shut.decals.empty());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives no view on a surface with no size") {
    std::uint32_t draws = 99;
    World world;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(world);
        add_model(app, world, 1, false);
        world.update_transforms();
        renderer.render(world, commands, platform::SurfaceSize{0, 0});
        draws = renderer.last_draw_count();
        world.registry().clear();
    });

    CHECK(draws == 0);
    CHECK_FALSE(last_frame().view.has_value());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives the camera and the first light") {
    World world;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        const Entity camera = add_camera(world);
        world.registry().get<Transform>(camera).position = Vec3{1.0f, 2.0f, 3.0f};
        const Entity sun = world.create_entity();
        world.registry().emplace<DirectionalLight>(
            sun, DirectionalLight{.direction = Vec3{0.0f, -2.0f, 0.0f},
                                  .ambient = 0.5f,
                                  .casts_shadows = false});
        add_model(app, world, 1, false);
        world.update_transforms();
        renderer.render(world, commands, k_size);
        world.registry().clear();
    });

    const FakeFrame& frame = last_frame();
    REQUIRE(frame.view.has_value());
    CHECK(frame.view->eye.x == Approx(1.0f));
    CHECK(frame.view->eye.z == Approx(3.0f));
    CHECK(frame.view->z_near == Approx(Camera{}.z_near));
    REQUIRE(frame.sun.has_value());
    CHECK(frame.sun->direction.y == Approx(-2.0f));
    CHECK(frame.sun->ambient == Approx(0.5f));
    CHECK_FALSE(frame.sun->casts_shadows);
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer tells which models cast shadows") {
    World world;
    std::uint32_t casters = 0;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(world);
        world.registry().emplace<DirectionalLight>(world.create_entity());
        add_model(app, world, 2, false);
        const Entity hidden = add_model(app, world, 1, false);
        world.registry().get<MeshRenderer>(hidden).casts_shadows = false;
        world.update_transforms();
        renderer.render(world, commands, k_size);
        casters = renderer.last_shadow_caster_count();
        world.registry().clear();
    });

    CHECK(casters == 2);
    CHECK(std::ranges::count_if(last_frame().meshes, [](const renderer::MeshDraw& mesh) {
              return !mesh.casts_shadows;
          }) == 1);
}

TEST_CASE("Renderer passes on why its module can't load its shaders") {
    FakeState state;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;
    state.script = {k_end_of_frame};
    App app(std::make_unique<FakePlatform>(state), k_config,
            std::make_unique<FakeDevice>(device_state));

    StartOnly game;
    game.backend = std::make_unique<FakeRenderer>(renderer_state);
    const core::Result<void> result = app.run(game);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().message.find("fake_renderer.txt") != std::string::npos);
    CHECK(game.renderer.backend() == nullptr);
}

TEST_CASE("Renderer gives the project's upscaler to a renderer that uses one") {
    const auto project = core::ModuleProject::load(core::ModuleProjectDefinition{
        "test", "[app]\nmax_fps = 0\n[modules.test]\nupscaler = [\"counting\"]\n",
        &register_counting_upscaler});
    REQUIRE(project.has_value());
    for (const bool takes : {true, false}) {
        FakeState state;
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        FakeDeviceState device_state;
        FakeRendererState renderer_state{.takes_upscaler = takes};
        state.script = {k_end_of_frame};
        g_upscaler_loads = 0;
        App app(std::make_unique<FakePlatform>(state), project.value().config(),
                std::make_unique<FakeDevice>(device_state), &project.value());
        StartOnly game;
        game.backend = std::make_unique<FakeRenderer>(renderer_state);
        REQUIRE(app.run(game).has_value());
        CHECK(renderer_state.upscaler != nullptr);
        CHECK(g_upscaler_loads == (takes ? 1 : 0));
    }
}

TEST_CASE("Renderer asks for clusters only when the project makes some (ADR 0194)") {
    for (const bool lists : {true, false}) {
        const auto project = core::ModuleProject::load(core::ModuleProjectDefinition{
            "test",
            lists ? "[app]\nmax_fps = 0\n[modules.test]\nmesh_clusterer = [\"counting\"]\n"
                  : "[app]\nmax_fps = 0\n[modules.test]\nupscaler = [\"counting\"]\n",
            lists ? &register_counting_clusterer : &register_counting_upscaler});
        REQUIRE(project.has_value());
        FakeState state;
        state.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        FakeDeviceState device_state;
        FakeRendererState renderer_state{.takes_clusters = true};
        state.script = {k_end_of_frame};
        App app(std::make_unique<FakePlatform>(state), project.value().config(),
                std::make_unique<FakeDevice>(device_state), &project.value());
        StartOnly game;
        game.backend = std::make_unique<FakeRenderer>(renderer_state);
        REQUIRE(app.run(game).has_value());
        CHECK(renderer_state.cluster_requests == (lists ? 1 : 0));
    }
}

TEST_CASE("Renderer needs a graphics device") {
    FakeState state;
    FakeRendererState renderer_state;
    state.script = {k_end_of_frame};
    App app(std::make_unique<FakePlatform>(state), k_config);

    StartOnly game;
    game.backend = std::make_unique<FakeRenderer>(renderer_state);
    CHECK_FALSE(app.run(game).has_value());
    CHECK_FALSE(renderer_state.started);
}

TEST_CASE("Renderer needs a renderer module in the project configuration") {
    FakeState state;
    FakeDeviceState device_state;
    state.script = {k_end_of_frame};
    App app(std::make_unique<FakePlatform>(state), k_config,
            std::make_unique<FakeDevice>(device_state));

    StartOnly game;
    CHECK_FALSE(app.run(game).has_value());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer adds its components to scene files") {
    const std::string_view scene = R"(
[entities.cam.camera]
vertical_fov = 40.0
target = [1.0, 2.0, 3.0]

[entities.sun.directional_light]
intensity = 7.0
)";

    Camera camera;
    DirectionalLight light;
    bool has_target = false;
    in_frame([&](App& app, Renderer&, rhi::CommandList&) {
        auto world = app.scenes().parse(scene);
        REQUIRE(world.has_value());
        Registry& registry = world.value()->registry();
        camera = registry.get<Camera>(world.value()->find("cam"));
        light = registry.get<DirectionalLight>(world.value()->find("sun"));
        has_target = camera.target.has_value();
    });

    CHECK(camera.vertical_fov_degrees == Approx(40.0f));
    REQUIRE(has_target);
    CHECK(camera.target->y == Approx(2.0f));
    CHECK(light.intensity == Approx(7.0f));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives the first fog, as the scene file or game has it") {
    const std::string_view scene = R"(
[entities.cam.camera]
target = [0.0, 0.0, -1.0]

[entities.mist.fog]
color = [0.1, 0.2, 0.3]
density = 0.5
start = 8.0
height = -2.0
falloff = 0.4
most = 0.9
sky = 0.25
sun_color = [0.6, 0.5, 0.4]
scattering = 1.5
forwardness = -0.2
reach = 30.0
patchiness = 0.75
patch_size = 3.0
drift = [0.5, 0.0, -1.0]

[entities.ghost.transform]
position = [0.0, 0.0, -5.0]
scale = [2.0, 1.0, 1.0]

[entities.ghost.fog_patch]
size = [1.0, 2.0, 3.0]
round = false
color = [0.4, 0.5, 0.6]
glow = [0.0, 0.3, 0.0]
density = 0.8
edge = 0.25
patchiness = 0.5
patch_size = 0.7
drift = [0.0, 0.2, 0.0]

[entities.clear.fog_patch]
density = 0.0
)";
    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        auto world = app.scenes().parse(scene);
        REQUIRE(world.has_value());
        world.value()->update_transforms();
        renderer.render(*world.value(), commands, k_size);
        CHECK(app.scenes().parse("[entities.plain.fog]\n").has_value());

        for (const std::string_view mistake :
             {"scattering = -1.0", "reach = -1.0", "density = -1.0", "start = -1.0",
              "falloff = -0.1", "most = 1.5", "sky = -0.5", "color = 3", "colour = [1, 1, 1]",
              "patchiness = 1.5", "patch_size = 0.0", "drift = 1.0"}) {
            CAPTURE(mistake);
            CHECK_FALSE(
                app.scenes().parse(std::format("[entities.a.fog]\n{}\n", mistake)).has_value());
        }
        CHECK(app.scenes().parse("[entities.plain.fog_patch]\n").has_value());
        for (const std::string_view mistake :
             {"size = [1.0, 0.0, 1.0]", "density = -1.0", "edge = 2.0", "patchiness = -0.1",
              "patch_size = 0.0", "shape = 1"}) {
            CAPTURE(mistake);
            CHECK_FALSE(app.scenes()
                            .parse(std::format("[entities.a.fog_patch]\n{}\n", mistake))
                            .has_value());
        }
    });
    const std::optional<renderer::Fog> fog = last_frame().fog;
    REQUIRE(fog.has_value());
    CHECK(fog->color.y == Approx(0.2f));
    CHECK(fog->density == Approx(0.5f));
    CHECK(fog->start == Approx(8.0f));
    CHECK(fog->height == Approx(-2.0f));
    CHECK(fog->falloff == Approx(0.4f));
    CHECK(fog->most == Approx(0.9f));
    CHECK(fog->sky == Approx(0.25f));
    CHECK(fog->sun_color.x == Approx(0.6f));
    CHECK(fog->scattering == Approx(1.5f));
    CHECK(fog->forwardness == Approx(-0.2f));
    CHECK(fog->reach == Approx(30.0f));
    CHECK(fog->patchiness == Approx(0.75f));
    CHECK(fog->patch_size == Approx(3.0f));
    CHECK(fog->drift.z == Approx(-1.0f));

    // Fog in one place, as large as it and its entity make it, and none for a clear one.
    REQUIRE(last_frame().fog_patches.size() == 1);
    const renderer::FogPatch& patch = last_frame().fog_patches[0];
    CHECK(patch.box.columns[0].x == Approx(2.0f));
    CHECK(patch.box.columns[1].y == Approx(2.0f));
    CHECK(patch.box.columns[2].z == Approx(3.0f));
    CHECK(patch.box.columns[3].z == Approx(-5.0f));
    CHECK_FALSE(patch.round);
    CHECK(patch.color.y == Approx(0.5f));
    CHECK(patch.glow.y == Approx(0.3f));
    CHECK(patch.density == Approx(0.8f));
    CHECK(patch.edge == Approx(0.25f));
    CHECK(patch.patchiness == Approx(0.5f));
    CHECK(patch.patch_size == Approx(0.7f));
    CHECK(patch.drift.y == Approx(0.2f));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives decals in their order, each from its box") {
    state.assets["data/bumps.png"] =
        encode_png(ImageData{.width = 2, .height = 2, .pixels = std::vector<std::byte>(16)});
    const std::string_view scene = R"(
[entities.cam.camera]
target = [0.0, 0.0, -1.0]

[entities.above.decal]
order = 2

[entities.stain.transform]
position = [1.0, 2.0, 3.0]
rotation = [0.0, 90.0, 0.0]

[entities.stain.decal]
normal_texture = "assets:/data/bumps.png"
normal_scale = 0.5
size = [4.0, 2.0, 1.0]
color = [0.1, 0.2, 0.3]
opacity = 0.4
roughness = 0.6
fade_angle = 60.0
order = -1
)";
    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        auto world = app.scenes().parse(scene);
        REQUIRE(world.has_value());
        world.value()->update_transforms();
        renderer.render(*world.value(), commands, k_size);

        for (const std::string_view mistake :
             {"size = [1.0, 0.0, 1.0]", "opacity = 2.0", "roughness = -1.0", "fade_angle = 90.0",
              "order = 0.5", "texture = \"assets:/none.png\"", "picture = 1"}) {
            CAPTURE(mistake);
            CHECK_FALSE(
                app.scenes().parse(std::format("[entities.a.decal]\n{}\n", mistake)).has_value());
        }
    });
    const std::vector<renderer::Decal>& decals = last_frame().decals;
    REQUIRE(decals.size() == 2);
    const renderer::Decal& stain = decals[0];
    // The picture's right edge, half of its 4 meters along +X, which the turn has made -Z.
    const core::Vec4 right = stain.box * core::Vec4{0.5f, 0.0f, 0.0f, 1.0f};
    CHECK(right.x == Approx(1.0f));
    CHECK(right.y == Approx(2.0f));
    CHECK(right.z == Approx(1.0f));
    CHECK(stain.color.z == Approx(0.3f));
    CHECK(stain.color.w == Approx(0.4f));
    CHECK_FALSE(stain.texture.is_valid());
    CHECK(stain.normal_texture.is_valid());
    CHECK(stain.normal_scale == Approx(0.5f));
    CHECK(stain.roughness == Approx(0.6f));
    CHECK(stain.fade_angle == Approx(core::radians(60.0f)));
    CHECK(decals[1].color.w == Approx(1.0f));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives the color grading, with a table that is one") {
    const auto png = [](std::uint32_t width, std::uint32_t height) {
        return encode_png(ImageData{.width = width,
                                    .height = height,
                                    .pixels = std::vector<std::byte>(4 * width * height)});
    };
    state.assets["data/night.png"] = png(16, 4);
    state.assets["data/photo.png"] = png(16, 8);
    // An image the build compressed as colors, which isn't there as a PNG.
    state.assets["textures/night.ktx2"] = std::vector<std::byte>(4);
    const std::string_view scene = R"(
[entities.cam.camera]
target = [0.0, 0.0, -1.0]

[entities.look.color_grading]
exposure = 1.0
temperature = -0.5
tint = 0.25
contrast = 1.5
saturation = 0.5
lift = [0.1, 0.0, 0.0]
gamma = [1.0, 2.0, 1.0]
gain = [1.0, 1.0, 3.0]
table = "assets:/data/night.png"
table_strength = 0.75
)";
    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        auto world = app.scenes().parse(scene);
        REQUIRE(world.has_value());
        world.value()->update_transforms();
        renderer.render(*world.value(), commands, k_size);

        for (const std::string_view mistake :
             {"contrast = -1.0", "saturation = -1.0", "gamma = [1.0, 0.0, 1.0]",
              "table = \"assets:/data/photo.png\"", "table = \"assets:/data/none.png\"",
              "warmth = 1.0"}) {
            CAPTURE(mistake);
            CHECK_FALSE(app.scenes()
                            .parse(std::format("[entities.a.color_grading]\n{}\n", mistake))
                            .has_value());
        }
        const auto compressed = app.scenes().parse(
            "[entities.a.color_grading]\ntable = \"assets:/textures/night.png\"\n");
        REQUIRE_FALSE(compressed.has_value());
        CHECK(compressed.error().message.find("textures") != std::string::npos);
        CHECK(compressed.error().message.find("numbers, not colors") != std::string::npos);
    });
    const std::optional<renderer::ColorGrading> grading = last_frame().grading;
    REQUIRE(grading.has_value());
    CHECK(grading->exposure == Approx(1.0f));
    CHECK(grading->temperature == Approx(-0.5f));
    CHECK(grading->tint == Approx(0.25f));
    CHECK(grading->contrast == Approx(1.5f));
    CHECK(grading->saturation == Approx(0.5f));
    CHECK(grading->lift.x == Approx(0.1f));
    CHECK(grading->gamma.y == Approx(2.0f));
    CHECK(grading->gain.z == Approx(3.0f));
    CHECK(grading->table.is_valid());
    CHECK(grading->table_size == 4);
    CHECK(grading->table_strength == Approx(0.75f));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives a spot light its picture, turned with it") {
    state.assets["data/slide.png"] =
        encode_png(ImageData{.width = 2, .height = 2, .pixels = std::vector<std::byte>(16)});
    const std::string_view scene = R"(
[entities.cam.camera]
target = [0.0, 0.0, -1.0]

[entities.lamp.transform]
rotation = [0.0, 0.0, 90.0]

[entities.lamp.spot_light]
pattern = "assets:/data/slide.png"
)";
    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        auto world = app.scenes().parse(scene);
        REQUIRE(world.has_value());
        world.value()->update_transforms();
        renderer.render(*world.value(), commands, k_size);
        CHECK_FALSE(app.scenes()
                        .parse("[entities.a.spot_light]\npattern = \"assets:/none.png\"\n")
                        .has_value());
    });
    REQUIRE(last_frame().lights.size() == 1);
    CHECK(last_frame().lights[0].pattern.is_valid());
    CHECK(last_frame().lights[0].right.y == Approx(1.0f));
    CHECK_FALSE(last_frame().grading.has_value());
    CHECK(last_frame().decals.empty());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives no fog in a world without one") {
    World world;
    in_frame([&](App&, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(world);
        world.update_transforms();
        renderer.render(world, commands, k_size);
    });
    CHECK_FALSE(last_frame().fog.has_value());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives the first wind, and none in a world without") {
    const std::string_view scene = R"(
[entities.cam.camera]
target = [0.0, 0.0, -1.0]

[entities.breeze.wind]
direction = [0.0, 0.0, -2.0]
strength = 1.5
gusts = 0.25
)";
    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        auto world = app.scenes().parse(scene);
        REQUIRE(world.has_value());
        world.value()->update_transforms();
        renderer.render(*world.value(), commands, k_size);
        CHECK(app.scenes().parse("[entities.plain.wind]\n").has_value());

        for (const std::string_view mistake :
             {"direction = [0, 1, 0]", "direction = 3", "strength = -1.0", "strength = nan",
              "gusts = 1.5", "gusts = -0.5", "speed = 2.0"}) {
            CAPTURE(mistake);
            CHECK_FALSE(
                app.scenes().parse(std::format("[entities.a.wind]\n{}\n", mistake)).has_value());
        }
    });
    const std::optional<renderer::Wind> wind = last_frame().wind;
    REQUIRE(wind.has_value());
    CHECK(wind->direction.z == Approx(-2.0f));
    CHECK(wind->strength == Approx(1.5f));
    CHECK(wind->gusts == Approx(0.25f));

    World calm;
    in_frame([&](App&, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(calm);
        calm.update_transforms();
        renderer.render(calm, commands, k_size);
    });
    CHECK_FALSE(last_frame().wind.has_value());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer reports a mistake in a mesh component") {
    std::string message;
    in_frame([&](App& app, Renderer&, rhi::CommandList&) {
        const auto missing_model = app.scenes().parse("[entities.a.mesh]\ntint = [1, 1, 1]\n");
        REQUIRE_FALSE(missing_model.has_value());
        message = missing_model.error().message;
    });
    CHECK(message.find("'model'") != std::string::npos);
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives the debug lines once, then clears them") {
    in_frame([](App& app, Renderer& renderer, rhi::CommandList& commands) {
        World world;
        add_camera(world);
        add_model(app, world, 1, false);
        world.update_transforms();

        renderer.debug_lines().line(Vec3{}, Vec3{1.0f, 0.0f, 0.0f}, core::Vec4{1, 0, 0, 1});
        renderer.debug_lines().box(Vec3{}, core::Quat{}, Vec3{1.0f, 1.0f, 1.0f},
                                   core::Vec4{0, 1, 0, 1});
        renderer.render(world, commands, k_size);
        CHECK(renderer.last_line_count() == 13);
        CHECK(renderer.debug_lines().empty());

        // Nothing is left over for the next frame.
        renderer.render(world, commands, k_size);
        CHECK(renderer.last_line_count() == 0);
    });

    REQUIRE(renderer_state.frames.size() == 2);
    CHECK(renderer_state.frames[0].lines.size() == 26);
    CHECK(renderer_state.frames[0].lines[1].position.x == Approx(1.0f));
    CHECK(renderer_state.frames[1].lines.empty());
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer drops debug lines when there is no camera") {
    in_frame([](App&, Renderer& renderer, rhi::CommandList& commands) {
        World world;
        renderer.debug_lines().cross(Vec3{}, 1.0f, core::Vec4{1, 1, 1, 1});
        renderer.render(world, commands, k_size);
        CHECK(renderer.last_line_count() == 0);
        CHECK(renderer.debug_lines().empty());
    });
    CHECK(last_frame().lines.empty());
}

TEST_CASE("DebugLines builds shapes out of line pairs") {
    DebugLines lines;
    lines.box(Vec3{}, core::Quat{}, Vec3{1.0f, 2.0f, 3.0f}, core::Vec4{});
    CHECK(lines.vertices().size() == 24);
    for (const DebugVertex& vertex : lines.vertices()) {
        CHECK(std::abs(vertex.position.x) == Approx(1.0f));
        CHECK(std::abs(vertex.position.y) == Approx(2.0f));
        CHECK(std::abs(vertex.position.z) == Approx(3.0f));
    }

    lines.clear();
    lines.circle(Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, 2.0f, core::Vec4{}, 8);
    CHECK(lines.vertices().size() == 16);
    for (const DebugVertex& vertex : lines.vertices()) {
        CHECK(vertex.position.y == Approx(1.0f));
        CHECK(core::length(vertex.position - Vec3{0.0f, 1.0f, 0.0f}) == Approx(2.0f));
    }

    lines.clear();
    lines.sphere(Vec3{}, core::Quat{}, 1.0f, core::Vec4{});
    lines.capsule(Vec3{}, core::Quat{}, 1.0f, 0.5f, core::Vec4{});
    CHECK(lines.vertices().size() % 2 == 0);
    for (const DebugVertex& vertex : lines.vertices()) {
        CHECK(std::abs(vertex.position.y) <= 1.5f + 1e-4f);
    }
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives a skinned part its joints and its posed box") {
    World world;
    std::size_t joints = 0;
    float posed_bottom = 0.0f;

    in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(world);
        // One joint, resting 2 above the model's origin, bound where the vertices are, so at rest
        // it lifts them by 2.
        ModelData data;
        data.vertices.resize(3);
        data.vertices[1].position = Vec3{1.0f, 0.0f, 0.0f};
        data.vertices[2].position = Vec3{0.0f, 1.0f, 0.0f};
        for (ModelVertex& vertex : data.vertices) {
            vertex.weights = {255, 0, 0, 0};
        }
        data.indices = {0, 1, 2};
        data.materials.emplace_back();
        data.parts.push_back(
            ModelPart{.first_index = 0, .index_count = 3, .material = 0, .bounds = {}, .skin = 0});
        data.skeleton.parents = {-1};
        data.skeleton.rest_pose.push_back(
            animation::JointTransform{.translation = Vec3{0.0f, 2.0f, 0.0f}});
        data.skeleton.names = {"root"};
        data.skins.push_back(ModelSkin{.joints = {0}, .inverse_bind = {core::Mat4{}}});
        const Entity entity = world.create_entity();
        world.registry().emplace<MeshRenderer>(
            entity, std::make_shared<const ModelAsset>(create_model_asset(*app.device(), data).value()));
        world.update_transforms();
        renderer.render(world, commands, k_size);

        const FakeFrame& frame = last_frame();
        REQUIRE(frame.meshes.size() == 1);
        joints = frame.meshes[0].joint_matrices.size();
        posed_bottom = frame.meshes[0].bounds.min.y;
        world.registry().clear();
    });

    // Without an animator, the rest pose: the box is the vertices' box, lifted by the joint.
    CHECK(joints == 1);
    CHECK(posed_bottom == Approx(2.0f));
}

TEST_CASE_FIXTURE(RenderFixture, "Renderer gives point and spot lights where their entities are") {
    World world;
    in_frame([&](App&, Renderer& renderer, rhi::CommandList& commands) {
        add_camera(world);
        const Entity bulb = world.create_entity();
        world.registry().get<Transform>(bulb).position = Vec3{1.0f, 2.0f, 3.0f};
        world.registry().emplace<PointLight>(
            bulb, PointLight{.intensity = 4.0f, .range = 5.0f, .casts_shadows = true});
        // A spot turned to point down: its -Z axis, a quarter turn about X.
        const Entity torch = world.create_entity();
        world.registry().get<Transform>(torch).rotation =
            core::quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, -1.5707963f);
        world.registry().emplace<SpotLight>(
            torch, SpotLight{.inner_angle = 10.0f, .outer_angle = 20.0f, .casts_shadows = true});
        world.update_transforms();
        renderer.render(world, commands, k_size);
        world.registry().clear();
    });

    const FakeFrame& frame = last_frame();
    REQUIRE(frame.lights.size() == 2);
    const auto point = std::ranges::find(frame.lights, renderer::LightType::Point,
                                         &renderer::Light::type);
    const auto spot = std::ranges::find(frame.lights, renderer::LightType::Spot,
                                        &renderer::Light::type);
    REQUIRE(point != frame.lights.end());
    REQUIRE(spot != frame.lights.end());
    CHECK(point->position.z == Approx(3.0f));
    CHECK(point->intensity == Approx(4.0f));
    CHECK(point->range == Approx(5.0f));
    CHECK(spot->direction.y == Approx(-1.0f));
    CHECK(spot->outer_angle == Approx(20.0f * 3.14159265f / 180.0f));
    CHECK(spot->casts_shadows);
    CHECK(point->casts_shadows);
}

namespace {

std::vector<std::byte> text_file(std::string_view text) {
    const auto bytes = std::as_bytes(std::span(text));
    return {bytes.begin(), bytes.end()};
}

float parameter_at(const FakeFrame& frame, std::size_t mesh, std::size_t offset) {
    float value = 0.0f;
    REQUIRE(mesh < frame.shader_parameters.size());
    REQUIRE(frame.shader_parameters[mesh].size() >= offset + sizeof(value));
    std::memcpy(&value, frame.shader_parameters[mesh].data() + offset, sizeof(value));
    return value;
}

// A game with one model, whose material a file gives the shader "sway".
struct MaterialFixture : RenderFixture {
    MaterialFixture() {
        std::string json = model_json(R"({"mesh":0})", k_attributes);
        const std::string_view material = R"({"pbrMetallicRoughness")";
        json.replace(json.find(material), material.size(),
                     R"({"name":"leaves","pbrMetallicRoughness")");
        state.assets["models/tree.glb"] = make_glb(json, triangle_binary());
        state.assets["models/tree.materials.toml"] =
            text_file("[leaves]\nshader = \"sway\"\nmoves = 0.5\nstrength = 0.2\n");
        renderer_state.material_shaders["sway"] = renderer::MaterialShaderInfo{
            .id = 3,
            .size = 28,
            .parameters = {
                {.name = "strength", .offset = 0, .components = 1, .fallback = {0.9f, 0, 0, 0}},
                {.name = "tip", .offset = 16, .components = 3, .fallback = {1, 2, 3, 0}}}};
    }

    // Draws a scene once.
    void draw(std::string_view scene, std::optional<double> time = std::nullopt) {
        in_frame([&](App& app, Renderer& renderer, rhi::CommandList& commands) {
            auto world = app.scenes().parse(scene);
            REQUIRE(world.has_value());
            world.value()->update_transforms();
            renderer.set_material_time(time);
            renderer.render(*world.value(), commands, k_size);
        });
    }
};

} // namespace

TEST_CASE_FIXTURE(MaterialFixture,
                  "A material file gives a model's parts the game's shader (ADR 0143)") {
    draw(R"(
[entities.cam.camera]
[entities.a.mesh]
model = "assets:/models/tree.glb"
entity_values = [0.25, 4.0]
[entities.b.mesh]
model = "assets:/models/tree.glb"
entity_values = [0.5, 1.0]
more_entity_values = [2.0, 3.0]
[entities.c.mesh]
model = "assets:/models/tree.glb"
[entities.c.mesh.parameters]
tip = [7.0, 8.0, 9.0]
)",
         42.0);

    const FakeFrame& frame = last_frame();
    CHECK(frame.material_time == Approx(42.0f));
    REQUIRE(frame.meshes.size() == 3);
    CHECK(renderer_state.material_loads == std::vector<std::string>{"sway"});
    REQUIRE(renderer_state.material_uses.size() == 1);
    CHECK(renderer_state.material_uses[0].moves);
    CHECK_FALSE(renderer_state.material_uses[0].skinned);

    std::size_t own = 0;
    std::size_t with_values = 0;
    std::vector<const std::byte*> shared;
    for (std::size_t index = 0; index < 3; ++index) {
        const renderer::MeshDraw& mesh = frame.meshes[index];
        CHECK(mesh.shader == 3);
        CHECK(mesh.shader_moves);
        // Room for the moves around the triangle, from 0 to 1.
        CHECK(mesh.bounds.min.x == Approx(-0.5f));
        CHECK(mesh.bounds.max.x == Approx(1.5f));
        // The file's value over the shader's default.
        CHECK(parameter_at(frame, index, 0) == Approx(0.2f));
        if (parameter_at(frame, index, 16) == 7.0f) {
            ++own;
            CHECK(parameter_at(frame, index, 24) == 9.0f);
        } else {
            CHECK(parameter_at(frame, index, 20) == 2.0f);
            shared.push_back(mesh.shader_parameters.data());
        }
        with_values +=
            mesh.entity_values == core::Vec2{0.25f, 4.0f} && mesh.more_entity_values == core::Vec2{}
                ? 1
                : 0;
        with_values += mesh.entity_values == core::Vec2{0.5f, 1.0f} &&
                               mesh.more_entity_values == core::Vec2{2.0f, 3.0f}
                           ? 1
                           : 0;
    }
    CHECK(own == 1);
    CHECK(with_values == 2);
    // The other two share their bytes, which is how they are drawn together.
    REQUIRE(shared.size() == 2);
    CHECK(shared[0] == shared[1]);
}

TEST_CASE_FIXTURE(MaterialFixture, "Without its shader, a material keeps the standard surface") {
    const std::string_view scene = "[entities.cam.camera]\n[entities.a.mesh]\n"
                                   "model = \"assets:/models/tree.glb\"\n";
    SUBCASE("it can't be loaded") {
        renderer_state.material_shaders.clear();
    }
    SUBCASE("the renderer module draws none") {
        renderer_state.draws_material_shaders = false;
    }
    SUBCASE("the file has a mistake") {
        state.assets["models/tree.materials.toml"] = text_file("[leaves]\nmoves = 1.0\n");
    }
    draw(scene);
    const FakeFrame& frame = last_frame();
    REQUIRE(frame.meshes.size() == 1);
    CHECK(frame.meshes[0].shader == 0);
    CHECK(frame.meshes[0].shader_parameters.empty());
    CHECK_FALSE(frame.meshes[0].shader_moves);
}

TEST_CASE_FIXTURE(MaterialFixture, "A mesh's parameters must be one to four numbers") {
    in_frame([&](App& app, Renderer&, rhi::CommandList&) {
        for (const std::string_view value : {"\"red\"", "[]", "[1, 2, 3, 4, 5]", "true"}) {
            CAPTURE(value);
            const auto world = app.scenes().parse(
                std::format("[entities.a.mesh]\nmodel = \"assets:/models/tree.glb\"\n"
                            "[entities.a.mesh.parameters]\ntip = {}\n",
                            value));
            REQUIRE_FALSE(world.has_value());
            CHECK(world.error().message.find("'tip'") != std::string::npos);
        }
    });
}

TEST_CASE("MaterialParameters keep one value for each name") {
    MaterialParameters parameters;
    CHECK(parameters.empty());
    parameters.set("strength", 0.5f);
    parameters.set("color", Vec3{1.0f, 2.0f, 3.0f});
    parameters.set("strength", core::Vec2{4.0f, 5.0f});
    REQUIRE(parameters.values().size() == 2);
    CHECK(parameters.find("strength")->count == 2);
    CHECK(parameters.find("strength")->value == core::Vec4{4.0f, 5.0f, 0.0f, 0.0f});
    CHECK(parameters.find("other") == nullptr);

    const renderer::MaterialShaderInfo info{
        .size = 4, .parameters = {{.name = "strength", .offset = 0, .components = 1}}};
    const std::vector<std::string> problems = check_material_parameters(info, parameters);
    REQUIRE(problems.size() == 2);
    CHECK(problems[0].find("takes 1 numbers, not 2") != std::string::npos);
    CHECK(problems[1].find("no parameter 'color'") != std::string::npos);

    parameters.remove("strength");
    CHECK(parameters.find("strength") == nullptr);
}
