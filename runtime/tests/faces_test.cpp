#include "dream/runtime/faces.h"

#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "fake_device.h"
#include "fake_platform.h"
#include "fake_renderer.h"
#include "posed_animation.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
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

// Writes each key's weight, after the other, over the first vertices' heights.
class FakeShapes final : public shape_keys::ShapeKeys {
public:
    explicit FakeShapes(bool& works) : m_works(works) {}
    bool shape(const shape_keys::Layout& layout, std::span<const std::byte> rest,
               std::span<const shape_keys::Key> keys, std::span<std::byte> shaped) const override {
        if (!m_works) {
            return false;
        }
        std::ranges::copy(rest, shaped.begin());
        for (std::size_t i = 0; i < keys.size(); ++i) {
            std::memcpy(shaped.data() + i * layout.stride + layout.position + sizeof(float),
                        &keys[i].weight, sizeof(float));
        }
        return true;
    }

private:
    bool& m_works;
};

// A triangle that no key moves, and one that "smile", "blink" and "open" do, without joints.
std::shared_ptr<const ModelAsset> face_model(rhi::Device& device) {
    ModelData data;
    data.vertices.resize(6);
    for (std::size_t i = 0; i < 6; ++i) {
        data.vertices[i].position = {static_cast<float>(i % 3), 0.0f, 0.0f};
    }
    data.indices = {0, 1, 2, 3, 4, 5};
    data.materials.emplace_back();
    data.parts = {ModelPart{.index_count = 3, .bounds = {}},
                  ModelPart{.first_index = 3, .index_count = 3, .bounds = {}, .reshapes = true}};
    for (const char* const name : {"smile", "blink", "open"}) {
        data.shape_keys.push_back(
            {.name = name, .moves = {{.vertex = 3, .position = {0.0f, 1.0f, 0.0f}}}});
    }
    const auto track = [](std::uint32_t key, float from, float to) {
        return ShapeKeyTrack{.key = key, .keys = {{0.0f, from}, {1.0f, to}}};
    };
    ModelClip talk{.name = "talk", .duration = 1.0f, .tracks = {}, .shape_tracks = {}};
    talk.shape_tracks = {track(2, 0.0f, 1.0f)};
    ModelClip grin{.name = "grin", .duration = 1.0f, .tracks = {}, .shape_tracks = {}};
    grin.shape_tracks = {track(0, 1.0f, 1.0f)};
    data.clips = {talk, grin};
    return std::make_shared<const ModelAsset>(create_model_asset(device, data).value());
}

struct Fixture {
    FakeState platform;
    FakeDeviceState device_state;
    FakeRendererState renderer_state;
    std::vector<core::Mat4> pose;
    const core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config,
            std::make_unique<FakeDevice>(device_state)};
    bool works = true;
    Renderer renderer;
    Animation animation;
    Faces faces;
    std::unique_ptr<World> world = std::make_unique<World>();
    Entity hero = world->create_entity();
    Entity camera = world->create_entity();

    Fixture() {
        platform.assets["shaders/fake_renderer.txt"] = std::vector<std::byte>(4);
        REQUIRE(
            renderer.initialize(app, std::make_unique<FakeRenderer>(renderer_state)).has_value());
        REQUIRE(animation.initialize(app, std::make_unique<PosedAnimation>(pose)).has_value());
        REQUIRE(faces.initialize(app, renderer, std::make_unique<FakeShapes>(works)).has_value());
        registry().emplace<MeshRenderer>(hero, face_model(*app.device()));
        registry().emplace<Face>(hero).seconds = 0.2f;
        registry().get<Transform>(camera).position = {0.0f, 0.0f, 5.0f};
        registry().emplace<Camera>(camera);
    }
    Registry& registry() {
        return world->registry();
    }
    Face& face() {
        return registry().get<Face>(hero);
    }
    void update(float seconds) {
        animation.update(*world, seconds);
        faces.update(*world, seconds);
    }
    // Draws a frame, and gives the two parts.
    std::vector<renderer::MeshDraw> draw() {
        world->update_transforms();
        rhi::CommandList* const commands = app.device()->begin_frame().value();
        REQUIRE(commands != nullptr);
        renderer.render(*world, *commands, {100, 100});
        REQUIRE_FALSE(renderer_state.frames.empty());
        return renderer_state.frames.back().meshes;
    }
    // The height that the last buffer written gives a vertex.
    float height(std::size_t vertex) {
        ModelVertex read;
        std::memcpy(static_cast<void*>(&read),
                    device_state.buffer_updates.back().data() + vertex * sizeof(ModelVertex),
                    sizeof(ModelVertex));
        return read.position.y;
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "A face shows what the game says, and comes to it in a little while") {
    CHECK(Faces::key_names(*registry().get<MeshRenderer>(hero).model) ==
          std::vector<std::string_view>{"smile", "blink", "open"});
    face().show("smile", 0.5f);
    update(0.1f);
    CHECK(face().weights == std::vector<float>{0.5f, 0.0f, 0.0f}); // At once the first time.
    face().show("smile", 1.0f);
    face().show("open", 1.0f);
    update(0.05f);
    CHECK(face().weights[0] == Approx(0.75f));
    CHECK(face().weights[2] == Approx(0.25f));
    update(1.0f);
    CHECK(face().weights[0] == 1.0f);
    face().hide("smile");
    update(0.1f);
    CHECK(face().weights[0] == Approx(0.5f));
    update(1.0f);
    CHECK(face().weights[0] == 0.0f);
    CHECK(face().weights[2] == 1.0f);
}

TEST_CASE_FIXTURE(Fixture, "Clips move a face, except for what the game shows") {
    Animator& animator = registry().emplace<Animator>(hero);
    animator.clip = "talk";
    update(0.5f);
    CHECK(animator.time == 0.5f);
    CHECK(face().weights[2] == Approx(0.5f));
    face().show("open", 0.1f);
    update(0.2f);
    CHECK(face().weights[2] == Approx(0.1f));
    face().hide("open");
    update(0.2f);
    CHECK(face().weights[2] == Approx(0.9f));

    SUBCASE("which fade from one to the next") {
        REQUIRE(animation.play(*world, hero, "grin", 1.0f).has_value());
        update(0.5f);
        CHECK(face().weights[0] == Approx(0.5f));
        CHECK(face().weights[2] == Approx(0.2f)); // Half of its clip at 1.4 s, around again.
        update(0.6f);
        CHECK(face().weights[0] == 1.0f);
        CHECK(face().weights[2] == 0.0f);
    }
}

TEST_CASE_FIXTURE(Fixture, "Eyes blink now and then") {
    face().blink = {"blink"};
    face().blink_every = 2.0f;
    int blinks = 0;
    int shut = 0;
    bool was = false;
    for (int i = 0; i < 6000; ++i) { // A minute.
        update(0.01f);
        const bool closed = face().weights[1] > 0.99f;
        blinks += closed && !was ? 1 : 0;
        shut += closed ? 1 : 0;
        was = closed;
    }
    CHECK(blinks > 20);
    CHECK(blinks < 40);
    CHECK(shut < 6000 / 20);
}

TEST_CASE_FIXTURE(Fixture, "Only the part that bends is drawn with vertices of its own") {
    update(0.1f);
    std::vector<renderer::MeshDraw> parts = draw();
    REQUIRE(parts.size() == 2);
    CHECK(parts[1].vertices == parts[0].vertices); // Nothing shows yet.
    CHECK(device_state.dynamic_buffers == 0);

    face().show("blink", 1.0f);
    update(0.1f);
    parts = draw();
    CHECK_FALSE(parts[1].vertices == parts[0].vertices);
    CHECK(parts[1].first_index == 0);
    CHECK(parts[1].reshaped);
    CHECK_FALSE(parts[0].reshaped);
    CHECK(device_state.buffer_updates.back().size() == 3 * sizeof(ModelVertex));
    CHECK(height(1) == Approx(0.5f));

    update(1.0f);
    CHECK(draw()[1].reshaped);
    CHECK(height(1) == 1.0f);
    CHECK(device_state.dynamic_buffers == 1);
    CHECK(device_state.buffer_updates.size() == 2);

    SUBCASE("which isn't written again while it stays as it is") {
        update(0.1f);
        parts = draw();
        CHECK_FALSE(parts[1].reshaped);
        CHECK(parts[1].vertices.index == 100);
        CHECK(device_state.buffer_updates.size() == 2);
    }
    SUBCASE("nor out of view") {
        registry().get<Transform>(hero).position = {0.0f, 0.0f, 50.0f};
        face().show("blink", 0.5f);
        update(1.0f);
        CHECK(draw()[1].vertices.index == 100);
        CHECK(device_state.buffer_updates.size() == 2);
        registry().get<Transform>(hero).position = {};
        CHECK(draw()[1].reshaped);
        CHECK(height(1) == 0.5f);
    }
    SUBCASE("and is tried again when the frame had no room") {
        device_state.updates_buffers = false;
        face().show("blink", 0.5f);
        update(1.0f);
        parts = draw();
        CHECK(parts[1].vertices.index == 100);
        CHECK_FALSE(parts[1].reshaped);
        device_state.updates_buffers = true;
        CHECK(draw()[1].reshaped);
        CHECK(height(1) == 0.5f);
    }
    SUBCASE("for each one") {
        const Entity other = world->create_entity();
        registry().emplace<MeshRenderer>(other, registry().get<MeshRenderer>(hero).model);
        registry().emplace<Face>(other).show("open", 1.0f);
        update(0.1f);
        parts = draw();
        REQUIRE(parts.size() == 4);
        CHECK_FALSE(parts[1].vertices == parts[3].vertices);
        CHECK(device_state.dynamic_buffers == 2);
    }
    SUBCASE("and not with a module that has no shapes") {
        works = false;
        face().show("blink", 0.5f);
        update(1.0f);
        parts = draw();
        CHECK(parts[1].vertices == parts[0].vertices);
        CHECK(parts[1].first_index == 3);
    }
}

TEST_CASE_FIXTURE(Fixture, "Scene files give faces") {
    const auto load = [&](std::string_view text) {
        const auto bytes = std::as_bytes(std::span(text));
        platform.assets["face.toml"] = std::vector<std::byte>(bytes.begin(), bytes.end());
        return app.scenes().load("assets:/face.toml");
    };
    const auto loaded = load("[entities.a.face]\nblink = [\"l\", \"r\"]\nblink_every = 3\n"
                             "[entities.a.face.shows]\nsmile = 0.25\n");
    REQUIRE_MESSAGE(loaded.has_value(), loaded.error().message);
    const World& scene = *loaded.value();
    const Face& made = scene.registry().get<Face>(scene.find("a"));
    CHECK(made.blink == std::vector<std::string>{"l", "r"});
    CHECK(made.blink_every == 3.0f);
    CHECK(made.shows.at("smile") == 0.25f);
    CHECK_FALSE(load("[entities.b.face]\nblink_every = 0\n").has_value());
    CHECK_FALSE(load("[entities.b.face]\nsmile = 1\n").has_value());
}
