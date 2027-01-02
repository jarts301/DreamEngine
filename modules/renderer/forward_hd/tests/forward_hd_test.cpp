#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/module_registry.h"
#include "dream/frame_generation/frame_generation.h"
#include "dream/ray_scene/ray_scene.h"
#include "dream/renderer/scene_renderer.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_renderer_forward_hd(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::renderer;
using namespace dream::renderer::tests;
using core::Mat4;
using core::Vec3;
using core::Vec4;
using doctest::Approx;

namespace {

constexpr platform::SurfaceSize k_size{800, 600};

struct Hd {
    FakeDeviceState state;
    FakeDevice device{state};
    std::unique_ptr<SceneRenderer> renderer;
    std::vector<std::string> files;

    explicit Hd(std::string_view settings = "",
                std::vector<rhi::TextureFormat> targets = {rhi::TextureFormat::Rg11B10Float,
                                                           rhi::TextureFormat::Rgba16Float,
                                                           rhi::TextureFormat::Depth32Float},
                upscaler::Upscaler* upscaler = nullptr, bool computes = false,
                bool clusters = false, frame_generation::FrameGenerator* generator = nullptr,
                bool pairs = false) {
        state.shows_pairs = pairs;
        state.computes = computes;
        state.draws_meshes = clusters;
        state.render_target_formats = std::move(targets);
        core::ModuleRegistry registry;
        REQUIRE(modules::register_renderer_forward_hd(registry).has_value());
        const core::Config config = core::Config::parse(settings).value();
        const std::vector<std::string> preference{"forward_hd"};
        auto created = registry.create<SceneRenderer>(preference, config);
        REQUIRE(created.has_value());
        renderer = std::move(created.value().instance);
        started = renderer->start(device);
        if (!started.has_value()) {
            return;
        }
        if (upscaler != nullptr) {
            takes_upscaler = renderer->set_upscaler(*upscaler);
        }
        if (generator != nullptr) {
            takes_generator = renderer->set_frame_generator(*generator);
        }
        if (clusters) {
            takes_clusters = renderer->use_clusters();
        }
        const FileReader reader =
            [this](std::string_view path) -> core::Result<std::vector<std::byte>> {
            files.emplace_back(path);
            return std::vector<std::byte>(4);
        };
        REQUIRE(renderer->load_shaders(reader).has_value());
        // What the start made isn't what these tests look at.
        state.calls.clear();
    }

    // What else the frame has: its fog, lights, decals and grading. Its size, view and meshes are
    // draw's.
    Frame more;

    FrameStats draw(std::span<const MeshDraw> meshes, Vec3 eye = Vec3{0.0f, 0.0f, 5.0f}) {
        const Mat4 projection =
            core::perspective(core::radians(60.0f), 800.0f / 600.0f, 0.1f, 100.0f);
        const View view{.view_projection =
                            projection * core::look_at(eye, eye - Vec3{0, 0, 5}, Vec3{0, 1, 0}),
                        .eye = eye,
                        .z_near = 0.1f,
                        .z_far = 100.0f};
        state.calls.clear();
        state.depth_clears.clear();
        state.color_clears.clear();
        state.instances.clear();
        rhi::CommandList* const commands = device.begin_frame().value();
        Frame frame = more;
        frame.size = k_size;
        frame.view = view;
        frame.meshes = meshes;
        const FrameStats stats = renderer->render(*commands, frame);
        REQUIRE(device.end_frame().has_value());
        return stats;
    }

    // The passes of the last frame that drew into textures.
    [[nodiscard]] auto target_passes() const {
        return std::ranges::count(state.calls, "render_targets");
    }

    core::Result<void> started;
    bool takes_upscaler = false;
    bool takes_clusters = false;
    bool takes_generator = false;
};

// Makes a picture of every frame but those that start over, and writes down what it is given.
class FakeGenerator final : public frame_generation::FrameGenerator {
public:
    core::Result<void> start(rhi::Device&) override {
        return {};
    }
    core::Result<void> load_shaders(const frame_generation::FileReader&) override {
        return {};
    }
    bool generate(rhi::CommandList&, const frame_generation::Frame& frame) override {
        frames.push_back(frame);
        return !frame.starts_over;
    }
    void draw(rhi::CommandList&, std::optional<rhi::TextureFormat> target) override {
        targets.push_back(target);
    }
    std::string_view describe() const override {
        return "fake";
    }

    std::vector<frame_generation::Frame> frames;
    std::vector<std::optional<rhi::TextureFormat>> targets;
};

// Writes down what the renderer asks of it.
class FakeUpscaler final : public upscaler::Upscaler {
public:
    core::Result<void> start(rhi::Device&) override {
        return {};
    }
    core::Result<void> load_shaders(const upscaler::FileReader&) override {
        return {};
    }
    bool upscale(rhi::CommandList&, const upscaler::Picture& picture,
                 platform::SurfaceSize output) override {
        pictures.push_back(picture);
        outputs.push_back(output);
        return works;
    }
    void draw(rhi::CommandList&, std::optional<rhi::TextureFormat> target) override {
        targets.push_back(target);
    }
    std::string_view describe() const override {
        return "fake";
    }

    bool works = true;
    std::vector<upscaler::Picture> pictures;
    std::vector<platform::SurfaceSize> outputs;
    std::vector<std::optional<rhi::TextureFormat>> targets;
};

// One that adds up frames.
class FakeAdder final : public upscaler::Upscaler {
public:
    core::Result<void> start(rhi::Device&) override {
        return {};
    }
    core::Result<void> load_shaders(const upscaler::FileReader&) override {
        return {};
    }
    bool upscale(rhi::CommandList&, const upscaler::Picture&, platform::SurfaceSize) override {
        ++pictures;
        return false;
    }
    void draw(rhi::CommandList&, std::optional<rhi::TextureFormat>) override {}
    bool adds_up_frames() const override {
        return true;
    }
    rhi::TextureHandle add_up(rhi::CommandList&, const upscaler::Scene& scene,
                              platform::SurfaceSize output) override {
        scenes.push_back(scene);
        outputs.push_back(output);
        return works ? rhi::TextureHandle{.index = 900, .generation = 1} : rhi::TextureHandle{};
    }
    std::string_view describe() const override {
        return "fake";
    }

    bool works = true;
    int pictures = 0;
    std::vector<upscaler::Scene> scenes;
    std::vector<platform::SurfaceSize> outputs;
};

const std::vector<rhi::TextureFormat> k_all_targets{rhi::TextureFormat::Rg11B10Float,
                                                    rhi::TextureFormat::Rgba16Float,
                                                    rhi::TextureFormat::Depth32Float};

MeshDraw part(std::uint64_t id, Vec3 position) {
    return MeshDraw{.vertices = {.index = 1, .generation = 1},
                    .indices = {.index = 2, .generation = 1},
                    .index_count = 36,
                    .model = core::translation(position),
                    .casts_shadows = false,
                    .bounds = {Vec3{-1, -1, -1}, Vec3{1, 1, 1}},
                    .id = id};
}

constexpr std::string_view k_no_bloom = "[renderer]\nbloom = false\n";

} // namespace

TEST_CASE("forward_hd draws the scene's depth first, then the scene against it") {
    Hd hd(k_no_bloom);
    const std::array meshes{part(1, {})};
    const FrameStats stats = hd.draw(meshes);

    // The first pass, ambient occlusion at half size and whole, the scene, and the anti-aliasing.
    CHECK(hd.target_passes() == 5);
    REQUIRE(hd.state.depth_clears.size() == 5);
    CHECK(hd.state.depth_clears[0] == 1.0f);
    // The scene keeps the depth of the first pass.
    CHECK_FALSE(hd.state.depth_clears[3].has_value());
    // The part is drawn twice and counted once.
    CHECK(std::ranges::count(hd.state.calls, "draw 0+36 x1") == 2);
    CHECK(stats.draws == 1);
}

TEST_CASE("forward_hd's pipelines take the lit pass's depth nearer, and not the first pass's") {
    // In the vertex shader, the two passes' triangles would be cut differently at the view's edges.
    Hd hd;
    std::size_t lit = 0;
    for (const rhi::PipelineDesc& desc : hd.state.pipelines) {
        if (desc.instance_stride == 0 || !desc.color_target.has_value() || !desc.depth_write) {
            continue; // Not of the scene's solid meshes, or of shadows.
        }
        if (desc.color_target == rhi::TextureFormat::Rg11B10Float) {
            CHECK(desc.depth_bias < 0.0f);
            ++lit;
        } else {
            CHECK(desc.depth_bias == 0.0f);
        }
    }
    CHECK(lit > 0);
}

TEST_CASE("forward_hd draws with its own lit shaders") {
    const Hd hd;
    const auto read = [&](std::string_view name) {
        return std::ranges::find(hd.files, std::string("assets:/shaders/") + std::string(name) +
                                               ".fake") != hd.files.end();
    };
    CHECK(read("hd_forward.frag"));
    CHECK(read("hd_forward_masked_fog_light_shadows.frag"));
    CHECK(read("hd_prepass_masked_skinned.vert"));
    CHECK(read("hd_temporal.frag"));
    CHECK_FALSE(read("forward.frag"));
    CHECK(read("hd_tonemap.frag"));
    CHECK(read("hd_fog_light.frag"));
    CHECK(read("hd_decal_surface.frag"));
    CHECK_FALSE(read("tonemap.frag"));
}

TEST_CASE("forward_hd's settings leave passes out") {
    const std::array meshes{part(1, {})};
    SUBCASE("without ambient occlusion") {
        Hd hd("[renderer]\nbloom = false\nambient_occlusion = false\n");
        hd.draw(meshes);
        CHECK(hd.target_passes() == 3);
    }
    SUBCASE("without anti-aliasing") {
        Hd hd("[renderer]\nbloom = false\nanti_aliasing = \"none\"\n");
        hd.draw(meshes);
        CHECK(hd.target_passes() == 4);
    }
    SUBCASE("without either, the scene is drawn as forward_plus draws it") {
        Hd hd("[renderer]\nbloom = false\nambient_occlusion = false\nanti_aliasing = \"none\"\n");
        hd.draw(meshes);
        CHECK(hd.target_passes() == 1);
        CHECK(hd.state.depth_clears[0] == 1.0f);
    }
    SUBCASE("a lower quality turns them off, and keeps the first pass") {
        Hd hd(k_no_bloom);
        hd.draw(meshes);
        CHECK(hd.renderer->set_quality(
            Quality{.ambient_occlusion = false, .temporal_anti_aliasing = false}));
        hd.draw(meshes);
        CHECK(hd.target_passes() == 2);
        CHECK(hd.renderer->set_quality(Quality{}));
        hd.draw(meshes);
        CHECK(hd.target_passes() == 5);
    }
    SUBCASE("on a device without the formats, there are none") {
        Hd hd("[renderer]\nbloom = false\n",
              {rhi::TextureFormat::Rg11B10Float, rhi::TextureFormat::Depth32Float});
        hd.draw(meshes);
        CHECK(hd.target_passes() == 1);
    }
}

TEST_CASE("forward_hd remembers where each part was") {
    Hd hd(k_no_bloom);
    // The first pass's first instance: how far the part moved along X, from its last model matrix's
    // first row, which follows the four columns of this frame's.
    const auto moved = [&] {
        REQUIRE_FALSE(hd.state.instances.empty());
        std::array<Vec4, 10> data{};
        REQUIRE(hd.state.instances[0].size() >= sizeof(data));
        std::memcpy(data.data(), hd.state.instances[0].data(), sizeof(data));
        return data[3].x - data[4].w;
    };
    const auto at = [&](std::uint64_t id, float x) {
        hd.draw(std::array{part(id, Vec3{x, 0.0f, 0.0f})});
        return moved();
    };
    CHECK(at(7, 0.0f) == Approx(0.0f));
    CHECK(at(7, 0.25f) == Approx(0.25f));
    CHECK(at(7, 0.25f) == Approx(0.0f));
    // Another part starts still, and so does one whose number isn't known.
    CHECK(at(8, 1.0f) == Approx(0.0f));
    CHECK(at(0, 0.5f) == Approx(0.0f));
    CHECK(at(0, 1.0f) == Approx(0.0f));
    // One that was away for a while starts again where it is.
    CHECK(at(7, 1.0f) == Approx(0.0f));
}

TEST_CASE("forward_hd lights the fog in two passes, when it catches light") {
    Hd hd(k_no_bloom);
    const std::array meshes{part(1, {})};
    hd.more.fog = Fog{.color = Vec3{0.5f, 0.5f, 0.5f}, .density = 0.1f};
    hd.draw(meshes);
    CHECK(hd.target_passes() == 5);
    hd.more.fog->scattering = 1.0f;
    hd.draw(meshes);
    // Its boxes, 160x90 in 8 by 8 slices: this frame's, the last one's and those added up.
    CHECK(std::ranges::count(hd.state.calls, "texture 1280x720") == 3);
    CHECK(hd.target_passes() == 7);
    hd.draw(meshes);
    CHECK(std::ranges::count(hd.state.calls, "texture 1280x720") == 0);
    CHECK(hd.target_passes() == 7);
    // A lower quality draws the fog alone.
    CHECK(hd.renderer->set_quality(Quality{.volumetric_fog = false}));
    hd.draw(meshes);
    CHECK(hd.target_passes() == 5);

    Hd without("[renderer]\nbloom = false\nvolumetric_fog = false\n");
    without.more.fog = hd.more.fog;
    without.draw(meshes);
    CHECK(without.target_passes() == 5);
}

TEST_CASE("forward_hd gathers the fog in patches, and in places of its own (ADR 0186)") {
    Hd hd(k_no_bloom);
    const std::array meshes{part(1, {})};
    // The block's numbers after its two matrices and three rows.
    const auto sent = [&](std::size_t index) {
        float value = 0.0f;
        REQUIRE(hd.state.last_draw_uniforms.size() >= (44 + index + 1) * sizeof(float));
        std::memcpy(&value, hd.state.last_draw_uniforms.data() + (44 + index) * sizeof(float),
                    sizeof(float));
        return value;
    };
    const auto boxes = [&] { return std::ranges::count(hd.state.calls, "vertices 3"); };
    hd.draw(meshes);
    const auto without = boxes();

    // Patches need no light in the fog.
    hd.more.fog = Fog{.patchiness = 0.5f, .patch_size = 2.0f, .drift = {1.0f, 0.0f, 0.0f}};
    hd.more.material_time = 515.0f; // 3 meters after they came again, at 512.
    hd.draw(meshes);
    CHECK(boxes() == without + 2);
    CHECK(sent(0) == Approx(3.0f));
    CHECK(sent(3) == Approx(0.5f));
    CHECK(sent(4) == Approx(0.5f));
    CHECK(sent(5) == Approx(0.0f));

    // A place of its own needs no fog around it. One without an inside is left out.
    const std::array places{FogPatch{.box = core::scaling(Vec3{2.0f, 1.0f, 1.0f}),
                                     .color = {2.0f, 1.0f, 1.0f},
                                     .glow = {0.25f, 0.0f, 0.0f},
                                     .density = 0.7f,
                                     .edge = 0.4f},
                            FogPatch{.box = core::scaling(Vec3{2.0f, 0.0f, 1.0f})}};
    hd.more.fog.reset();
    hd.more.fog_patches = places;
    hd.draw(meshes);
    CHECK(boxes() == without + 2);
    CHECK(sent(5) == Approx(1.0f));
    CHECK(sent(8) == Approx(0.5f));
    // Its color over a plain fog's, and its glow.
    CHECK(sent(8 + 12) == Approx(2.0f * 0.75f + 0.25f));
    CHECK(sent(8 + 15) == Approx(0.7f));
    CHECK(sent(8 + 16) == Approx(0.4f));
    CHECK(sent(8 + 17) == Approx(1.0f));

    // The nearest, when there are too many.
    std::vector<FogPatch> many;
    for (int index = 0; index < 40; ++index) {
        many.push_back(
            FogPatch{.box = core::translation(Vec3{0.0f, 0.0f, -static_cast<float>(40 - index)}),
                     .density = static_cast<float>(40 - index)});
    }
    hd.more.fog_patches = many;
    hd.draw(meshes);
    CHECK(sent(5) == Approx(32.0f));
    CHECK(sent(8 + 15) == Approx(1.0f));

    CHECK(hd.renderer->set_quality(Quality{.volumetric_fog = false}));
    hd.draw(meshes);
    CHECK(boxes() == without);
}

TEST_CASE("forward_hd draws the decals in view over the first pass, in runs") {
    Hd hd(k_no_bloom);
    const std::array meshes{part(1, {})};
    const rhi::TextureHandle stain{.index = 7, .generation = 1};
    const auto decal = [](Vec3 position, rhi::TextureHandle texture = {}) {
        return Decal{.box = core::translation(position), .texture = texture};
    };
    // One is behind the camera, and one can't be seen.
    const std::array decals{decal({}), decal({0.5f, 0.0f, 0.0f}), decal({0.0f, 0.0f, 50.0f}),
                            decal({0.0f, 0.5f, 0.0f}, stain),
                            Decal{.box = core::translation({}), .color = Vec4{}}};
    hd.more.decals = decals;
    const FrameStats stats = hd.draw(meshes);
    CHECK(stats.decals == 3);
    // Their colors and their surface, each in two draws.
    CHECK(hd.target_passes() == 7);
    CHECK(std::ranges::count(hd.state.calls, "draw 0+36 x2") == 2);

    SUBCASE("which is drawn for them alone too") {
        Hd plain("[renderer]\nbloom = false\nambient_occlusion = false\nanti_aliasing = "
                 "\"none\"\n");
        plain.draw(meshes);
        CHECK(plain.target_passes() == 1);
        plain.more.decals = decals;
        plain.draw(meshes);
        CHECK(plain.target_passes() == 4);
        CHECK_FALSE(plain.state.depth_clears.back() == 1.0f);
    }
    SUBCASE("unless the project has none") {
        Hd none("[renderer]\nbloom = false\ndecals = false\n");
        none.more.decals = decals;
        CHECK(none.draw(meshes).decals == 0);
        CHECK(none.target_passes() == 5);
    }
    SUBCASE("and a part that takes none says so in its first pass") {
        hd.more.decals = {};
        std::array bare{part(1, {})};
        const auto opacity = [&] {
            hd.draw(bare);
            std::array<Vec4, 4> model{};
            REQUIRE(hd.state.instances[0].size() >= sizeof(model));
            std::memcpy(model.data(), hd.state.instances[0].data(), sizeof(model));
            return model[3].w;
        };
        CHECK(opacity() == Approx(1.0f));
        bare[0].takes_decals = false;
        CHECK(opacity() == Approx(-2.0f));
    }
}

TEST_CASE("forward_hd copies the picture a light shines through once") {
    Hd hd(k_no_bloom);
    const std::array meshes{part(1, {})};
    std::array lights{Light{.type = LightType::Spot,
                            .position = Vec3{0.0f, 2.0f, 0.0f},
                            .direction = Vec3{0.0f, -1.0f, 0.0f},
                            .range = 10.0f,
                            .pattern = {.index = 7, .generation = 1}}};
    hd.more.lights = lights;
    hd.draw(meshes);
    CHECK(std::ranges::count(hd.state.calls, "texture 1024x1024") == 1);
    CHECK(hd.target_passes() == 6);
    hd.draw(meshes);
    CHECK(hd.target_passes() == 5);
    // Another picture gets a place of its own, over nothing else.
    lights[0].pattern.index = 8;
    hd.draw(meshes);
    CHECK(hd.target_passes() == 6);
    CHECK(std::ranges::count(hd.state.calls, "scissor 256 0 256 256") == 1);
    lights[0].pattern.index = 7;
    hd.draw(meshes);
    CHECK(hd.target_passes() == 5);
}

namespace {

BakedRoom baked_room(std::array<std::uint32_t, 3> points, bool picture) {
    const std::size_t rows = baked_point_rows(points) + (picture ? k_baked_picture_rows : 0);
    return {.points = points,
            .picture = picture,
            .texels = std::make_shared<const std::vector<std::byte>>(rows * k_baked_width *
                                                                     k_baked_texel_bytes)};
}

} // namespace

TEST_CASE("forward_hd draws the light of rooms once the graphics card has all of it (ADR 0187)") {
    Hd hd(k_no_bloom);
    CHECK(hd.renderer->draws_baked_light());
    BakedRoom room = baked_room({4, 4, 4}, true);
    const std::weak_ptr<const std::vector<std::byte>> texels = room.texels;
    const auto id = hd.renderer->load_baked_light(std::move(room));
    REQUIRE_MESSAGE(id.has_value(), id.error().message);
    const std::array lights{BakedLight{.room = id.value(), .half_size = {3.0f, 3.0f, 3.0f}}};
    hd.more.baked_light = lights;
    const std::array meshes{part(1, Vec3{})};

    const auto bound = [&] {
        return std::ranges::any_of(hd.state.calls, [](const std::string& call) {
            return call.ends_with(" at 13") && call != "bind_texture 0 at 13";
        });
    };
    // 139 rows, of which a frame sends 128, and it is drawn from the frame after the last.
    CHECK(hd.draw(meshes).baked_rooms == 0);
    CHECK_FALSE(texels.expired());
    CHECK(hd.draw(meshes).baked_rooms == 0);
    CHECK(texels.expired());
    CHECK_FALSE(bound());
    CHECK(hd.draw(meshes).baked_rooms == 1);
    CHECK(bound());

    SUBCASE("not when it is out of view") {
        const std::array away{BakedLight{.room = id.value(),
                                         .to_room = core::translation(Vec3{0.0f, 0.0f, -50.0f}),
                                         .half_size = {3.0f, 3.0f, 3.0f}}};
        hd.more.baked_light = away;
        CHECK(hd.draw(meshes).baked_rooms == 0);
    }
    SUBCASE("nor once it is let go of") {
        hd.renderer->unload_baked_light(id.value());
        CHECK(hd.draw(meshes).baked_rooms == 0);
    }
}

TEST_CASE("forward_hd takes rooms while there is space, and only whole ones") {
    Hd hd("[renderer]\nbaked_light_rows = 256\n");
    CHECK_FALSE(hd.renderer->load_baked_light({}).has_value());
    CHECK_FALSE(hd.renderer->load_baked_light(baked_room({1, 4, 4}, false)).has_value());
    BakedRoom cut = baked_room({4, 4, 4}, false);
    cut.points = {8, 8, 8};
    CHECK_FALSE(hd.renderer->load_baked_light(cut).has_value());

    // 90 rows each.
    const auto first = hd.renderer->load_baked_light(baked_room({10, 8, 8}, false));
    REQUIRE(first.has_value());
    REQUIRE(hd.renderer->load_baked_light(baked_room({10, 8, 8}, false)).has_value());
    CHECK_FALSE(hd.renderer->load_baked_light(baked_room({10, 8, 8}, false)).has_value());
    // The space of one that is gone is used again.
    hd.renderer->unload_baked_light(first.value());
    CHECK(hd.renderer->load_baked_light(baked_room({10, 8, 8}, false)).has_value());
}

TEST_CASE("forward_hd keeps each frame for the next one's reflections, when asked (ADR 0188)") {
    const std::array meshes{part(1, Vec3{})};
    const auto reads_last = [](const Hd& hd) {
        return std::ranges::any_of(hd.state.calls, [](const std::string& call) {
            return call.ends_with(" at 14") && call != "bind_texture 0 at 14";
        });
    };
    Hd without(k_no_bloom);
    without.draw(meshes);
    const auto passes = without.target_passes();
    CHECK_FALSE(without.renderer->features().screen_reflections);

    Hd hd("[renderer]\nbloom = false\nscreen_reflections = true\n");
    CHECK(hd.renderer->features().screen_reflections);
    hd.draw(meshes);
    CHECK(hd.target_passes() == passes + 1);
    CHECK_FALSE(reads_last(hd));
    hd.draw(meshes);
    CHECK(reads_last(hd));

    // A lower quality leaves them out.
    REQUIRE(hd.renderer->set_quality(Quality{.screen_reflections = false}));
    hd.draw(meshes);
    CHECK(hd.target_passes() == passes);
    CHECK_FALSE(reads_last(hd));
}

TEST_CASE("forward_hd refuses settings it doesn't know") {
    CHECK_FALSE(Hd("[renderer]\ndecals = 1\n").started.has_value());
    CHECK_FALSE(Hd("[renderer]\nvolumetric_fog = \"on\"\n").started.has_value());
    CHECK_FALSE(Hd("[renderer]\nambient_occlusion = 3\n").started.has_value());
    CHECK_FALSE(Hd("[renderer]\nambient_occlusion_radius = 0.0\n").started.has_value());
    CHECK_FALSE(Hd("[renderer]\nambient_occlusion_strength = 9.0\n").started.has_value());
    CHECK_FALSE(Hd("[renderer]\nanti_aliasing = \"fxaa\"\n").started.has_value());
}

TEST_CASE("forward_hd gives an upscaler that adds up frames the scene before tone mapping") {
    FakeAdder upscaler;
    Hd hd(k_no_bloom, k_all_targets, &upscaler);
    const std::array meshes{part(1, {})};

    // At full size, the renderer smooths edges itself.
    CHECK_FALSE(hd.draw(meshes).upscaled);
    CHECK(upscaler.scenes.empty());

    Quality quality;
    quality.render_scale = 0.5f;
    REQUIRE(hd.renderer->set_quality(quality));
    CHECK(hd.draw(meshes).upscaled);
    const auto passes = hd.target_passes();
    CHECK(hd.draw(meshes).upscaled);
    REQUIRE(upscaler.scenes.size() == 2);
    CHECK(upscaler.pictures == 0);
    CHECK(upscaler.outputs[0] == k_size);
    const upscaler::Scene& first = upscaler.scenes[0];
    const upscaler::Scene& second = upscaler.scenes[1];
    CHECK(first.color.is_valid());
    CHECK(first.depth.is_valid());
    CHECK(first.motion.is_valid());
    CHECK(first.size == platform::SurfaceSize{400, 300});
    CHECK(first.z_near == Approx(0.1f));
    CHECK(first.z_far == Approx(100.0f));
    CHECK(first.starts_over);
    CHECK_FALSE(second.starts_over);
    // Each frame is moved elsewhere, by half a pixel at most.
    CHECK(first.jitter.x != second.jitter.x);
    CHECK(std::abs(second.jitter.x) <= 0.5f);
    CHECK(std::abs(second.jitter.y) <= 0.5f);
    // A camera that stands still takes every place to itself.
    CHECK(second.clip_to_last.columns[0].x == Approx(1.0f));
    CHECK(second.clip_to_last.columns[3].x == Approx(0.0f));

    // A camera that jumped elsewhere starts over.
    CHECK(hd.draw(meshes, Vec3{0.0f, 0.0f, 50.0f}).upscaled);
    CHECK(upscaler.scenes[2].starts_over);

    // When it makes nothing, the renderer smooths edges itself from the next frame on.
    upscaler.works = false;
    CHECK_FALSE(hd.draw(meshes).upscaled);
    CHECK_FALSE(hd.draw(meshes).upscaled);
    CHECK(upscaler.scenes.size() == 4);
    CHECK(hd.target_passes() > passes);

    // Without anti-aliasing there is nothing to add up.
    upscaler.works = true;
    quality.temporal_anti_aliasing = false;
    REQUIRE(hd.renderer->set_quality(quality));
    CHECK_FALSE(hd.draw(meshes).upscaled);
    CHECK(upscaler.scenes.size() == 4);
}

TEST_CASE("forward_hd gives an upscaler the scene drawn smaller than the window") {
    FakeUpscaler upscaler;
    Hd hd(k_no_bloom, k_all_targets, &upscaler);
    CHECK(hd.takes_upscaler);
    CHECK(hd.renderer->features().upscaling);
    const std::array meshes{part(1, {})};

    // As large as the window, there is nothing to do.
    CHECK_FALSE(hd.draw(meshes).upscaled);
    CHECK(upscaler.pictures.empty());
    const auto passes = hd.target_passes();

    CHECK(hd.renderer->set_quality(Quality{.render_scale = 0.5f}));
    CHECK(hd.draw(meshes).upscaled);
    // One pass more, for its picture.
    CHECK(hd.target_passes() == passes + 1);
    REQUIRE(upscaler.pictures.size() == 1);
    CHECK(upscaler.pictures[0].color.is_valid());
    CHECK(upscaler.pictures[0].size == platform::SurfaceSize{400, 300});
    CHECK(upscaler.outputs[0] == k_size);
    REQUIRE(upscaler.targets.size() == 1);
    CHECK_FALSE(upscaler.targets[0].has_value());

    // With a color filter, it draws into the filter's target, not the window.
    hd.more.color_filter = Mat4{};
    CHECK(hd.draw(meshes).upscaled);
    REQUIRE(upscaler.targets.size() == 2);
    CHECK(upscaler.targets[1] == rhi::TextureFormat::Rgba8Srgb);
    hd.more.color_filter.reset();

    // One that makes nothing of the picture leaves the renderer to stretch the scene.
    upscaler.works = false;
    CHECK_FALSE(hd.draw(meshes).upscaled);
    CHECK(upscaler.targets.size() == 2);
}

TEST_CASE("forward_hd says what it can do, whatever the quality") {
    CHECK(Hd().renderer->features() == Features{.ambient_occlusion = true,
                                                .temporal_anti_aliasing = true,
                                                .volumetric_fog = true});
    Hd hd("[renderer]\nambient_occlusion = false\n");
    CHECK(hd.renderer->set_quality(Quality{.temporal_anti_aliasing = false}));
    CHECK(hd.renderer->features() ==
          Features{.temporal_anti_aliasing = true, .volumetric_fog = true});
}

namespace {

// Sixty-four copies around the world's middle, in one cell.
struct Grove {
    std::array<CrowdCell, 1> cells{CrowdCell{.first = 0,
                                             .count = 64,
                                             .bounds = {Vec3{-4, -1, -4}, Vec3{4, 1, 4}},
                                             .smallest_scale = 0.5f,
                                             .largest_scale = 1.0f}};
    std::array<Crowd, 1> crowds{Crowd{.mesh = part(1, {}),
                                      .copies = {.index = 7, .generation = 1},
                                      .cells = cells,
                                      .reach = 50.0f}};
};

std::ptrdiff_t starting(const Hd& hd, std::string_view with) {
    return std::ranges::count_if(hd.state.calls,
                                 [&](const std::string& call) { return call.starts_with(with); });
}

} // namespace

TEST_CASE("forward_hd has the graphics card choose a crowd's copies (ADR 0191)") {
    Hd plain(k_no_bloom);
    CHECK_FALSE(plain.renderer->draws_crowds());

    Hd hd(k_no_bloom, k_all_targets, nullptr, true);
    REQUIRE(hd.renderer->draws_crowds());
    Grove grove;
    hd.more.crowds = grove.crowds;
    FrameStats stats = hd.draw({});
    CHECK(stats.crowd_copies == 64);
    CHECK(stats.crowd_shadows == 0);
    // The draws made, then the copies chosen, then drawn twice: the first pass and the scene.
    CHECK(starting(hd, "dispatch") == 2);
    CHECK(starting(hd, "storage 7 at 0") >= 1);
    CHECK(starting(hd, "indirect") == 2);

    // Out of reach, or behind the camera, there is nothing to choose.
    grove.crowds[0].reach = 0.5f;
    CHECK(hd.draw({}).crowd_copies == 0);
    CHECK(starting(hd, "dispatch") == 0);
    grove.crowds[0].reach = 50.0f;
    CHECK(hd.draw({}, Vec3{0.0f, 0.0f, -20.0f}).crowd_copies == 0);

    // A lowered quality doesn't look as far.
    grove.crowds[0].reach = 60.0f;
    CHECK(hd.draw({}, Vec3{0.0f, 0.0f, 40.0f}).crowd_copies == 64);
    CHECK(hd.renderer->set_quality(Quality{.crowd_reach_scale = 0.5f}));
    CHECK(hd.draw({}, Vec3{0.0f, 0.0f, 40.0f}).crowd_copies == 0);
}

TEST_CASE("forward_hd draws a crowd's detailed and plain versions apart") {
    Hd hd(k_no_bloom, k_all_targets, nullptr, true);
    Grove grove;
    // Good enough from some way into the cell, and then only from far past it.
    std::array lods{MeshLod{.first_index = 36, .index_count = 12, .error = 0.01f}};
    grove.crowds[0].mesh.lods = lods;
    hd.more.crowds = grove.crowds;
    hd.draw({});
    CHECK(starting(hd, "indirect") == 4);
    lods[0].error = 1.0f;
    hd.draw({});
    CHECK(starting(hd, "indirect") == 2);
}

TEST_CASE("forward_hd draws water over a copy of the scene (ADR 0193)") {
    Hd hd(k_no_bloom);
    REQUIRE(hd.renderer->draws_water());
    const std::array meshes{part(1, {})};
    hd.draw(meshes);
    const auto passes = hd.target_passes();

    std::array lakes{WaterSurface{.to_world = core::translation(Vec3{0.0f, -1.0f, 0.0f})}};
    lakes[0].waves[0] = Vec4{1.0f, 0.0f, 0.0f, 0.1f};
    hd.more.water = lakes;
    FrameStats stats = hd.draw(meshes);
    CHECK(stats.water == 1);
    // The copy, and a pass over it that keeps the scene's depth.
    CHECK(hd.target_passes() == passes + 2);
    CHECK(std::ranges::count(hd.state.calls, "draw_uniforms 240") == 1);
    std::array<float, 60> given{};
    REQUIRE(hd.state.last_draw_uniforms.size() == sizeof(given));
    std::memcpy(given.data(), hd.state.last_draw_uniforms.data(), sizeof(given));
    CHECK(given[1] == Approx(-1.0f));
    CHECK(given[6] == Approx(10.0f));
    // How far it looks for what it mirrors, which a lowered quality leaves out.
    CHECK(given[23] == Approx(40.0f));
    CHECK(hd.renderer->set_quality(Quality{.screen_reflections = false}));
    hd.draw(meshes);
    std::memcpy(given.data(), hd.state.last_draw_uniforms.data(), sizeof(given));
    CHECK(given[23] == 0.0f);

    // Water out of view costs nothing.
    lakes[0].to_world = core::translation(Vec3{0.0f, -1.0f, 80.0f});
    CHECK(hd.draw(meshes).water == 0);
    CHECK(hd.target_passes() == passes);
}

TEST_CASE("forward_hd draws water without a first pass") {
    Hd hd("[renderer]\nbloom = false\nambient_occlusion = false\nanti_aliasing = \"none\"\n"
          "decals = false\n");
    const std::array lakes{WaterSurface{.to_world = core::translation(Vec3{0.0f, -1.0f, 0.0f})}};
    hd.more.water = lakes;
    CHECK(hd.draw({}).water == 1);
}

TEST_CASE("forward_hd draws detailed parts in clusters (ADR 0194)") {
    std::array meshes{part(1, {}), part(2, {2.0f, 0.0f, 0.0f}), part(3, {})};
    // The third is another model, without clusters.
    meshes[2].vertices.index = 5;
    for (std::size_t at = 0; at < 2; ++at) {
        meshes[at].clusters = {.buffer = {.index = 9, .generation = 1},
                               .first = 4,
                               .count = 40,
                               .vertices_at = 200,
                               .triangles_at = 300};
    }

    // A device without mesh shaders isn't asked for them, and draws the parts whole.
    Hd plain(k_no_bloom);
    CHECK_FALSE(plain.renderer->use_clusters());
    CHECK(plain.draw(meshes).clusters == 0);
    CHECK(starting(plain, "mesh tasks") == 0);
    CHECK_FALSE(Hd("[renderer]\nmesh_shaders = false\n", k_all_targets, nullptr, false, true)
                    .takes_clusters);

    Hd hd(k_no_bloom, k_all_targets, nullptr, false, true);
    REQUIRE(hd.takes_clusters);
    const FrameStats stats = hd.draw(meshes);
    CHECK(stats.draws == 3);
    CHECK(stats.clusters == 80);
    // Each part by itself, 32 clusters to a task, in the first pass and the lit one.
    CHECK(starting(hd, "mesh tasks 2") == 4);
    CHECK(starting(hd, "storage 9 at 0") == 2);
    CHECK(starting(hd, "storage 1 at 1") == 2);
    CHECK(starting(hd, "draw 0+36") == 2);

    // What the shaders are told: which clusters, and where the camera is in the model's space.
    REQUIRE(hd.state.mesh_draws.size() == 4);
    struct Told {
        std::array<Vec4, 10> instance;
        std::array<Vec4, 5> planes;
        Vec4 eye;
        std::array<std::uint32_t, 4> counts;
    };
    REQUIRE(hd.state.mesh_draws[1].size() == sizeof(Told));
    Told told;
    std::memcpy(&told, hd.state.mesh_draws[1].data(), sizeof(Told));
    CHECK(told.counts == std::array{4u, 40u, 200u, 300u});
    CHECK(told.eye.x == Approx(-2.0f));
    CHECK(told.eye.z == Approx(5.0f));
    CHECK(told.eye.w == 1.0f);
    // The part's middle is seen, and what is far behind the camera isn't.
    for (const Vec4& plane : told.planes) {
        CHECK(plane.w > 0.0f);
    }
    CHECK(std::ranges::any_of(told.planes,
                              [](const Vec4& plane) { return plane.z * 50.0f + plane.w < 0.0f; }));

    // Both sides of a double-sided part are seen, so no cluster faces away. A simpler version
    // has no clusters.
    hd.state.mesh_draws.clear();
    meshes[0].material.double_sided = true;
    const std::array lods{MeshLod{.first_index = 36, .index_count = 12, .error = 0.0f}};
    meshes[1].lods = lods;
    CHECK(hd.draw(meshes).clusters == 40);
    REQUIRE(hd.state.mesh_draws.size() == 2);
    std::memcpy(&told, hd.state.mesh_draws[1].data(), sizeof(Told));
    CHECK(told.eye.w == 0.0f);
}

TEST_CASE("forward_hd makes the fog's pipelines for parts in clusters too") {
    std::array meshes{part(1, {})};
    meshes[0].clusters = {.buffer = {.index = 9, .generation = 1}, .count = 1};
    Hd hd(k_no_bloom, k_all_targets, nullptr, false, true);
    hd.draw(meshes);
    const auto lit_with = [&] {
        // The pipeline bound last before the last mesh draw.
        std::string bound;
        std::string found;
        for (const std::string& call : hd.state.calls) {
            if (call.starts_with("pipeline ")) {
                bound = call;
            } else if (call.starts_with("mesh tasks")) {
                found = bound;
            }
        }
        return found;
    };
    const std::string clear = lit_with();
    CHECK_FALSE(clear.empty());
    hd.more.fog = Fog{.density = 0.1f};
    hd.draw(meshes);
    CHECK(lit_with() != clear);
}

namespace {

// Takes every solid but those it is told to leave out.
class FakeRayScene final : public ray_scene::RayScene {
public:
    core::Result<void> start(rhi::Device&) override {
        return {};
    }
    bool build(rhi::CommandList&, std::span<const ray_scene::Solid> solids,
               std::span<std::uint8_t> included) override {
        seen.assign(solids.begin(), solids.end());
        std::ranges::fill(included, static_cast<std::uint8_t>(waiting ? 0 : 1));
        ++builds;
        return works;
    }
    std::string_view describe() const override {
        return "fake";
    }

    bool works = true;
    bool waiting = false;
    int builds = 0;
    std::vector<ray_scene::Solid> seen;
};

// Shadows alone by rays, without reflections and light between surfaces.
constexpr std::string_view k_only_ray_shadows =
    "[renderer]\nbloom = false\nray_traced_reflections = false\nray_traced_light = false\n";

// A renderer with a ray scene, and a frame with the sun.
struct Traced : Hd {
    FakeRayScene scene;

    explicit Traced(std::string_view settings = k_only_ray_shadows) : Hd(settings) {
        takes = renderer->set_ray_scene(scene);
        REQUIRE(renderer
                    ->load_shaders([](std::string_view) -> core::Result<std::vector<std::byte>> {
                        return std::vector<std::byte>(4);
                    })
                    .has_value());
        more.sun = Sunlight{};
        more.sun->casts_shadows = true;
    }

    bool takes = false;
};

MeshDraw caster(std::uint64_t id, Vec3 position) {
    MeshDraw mesh = part(id, position);
    mesh.casts_shadows = true;
    return mesh;
}

} // namespace

TEST_CASE("forward_hd finds shadows by rays where there is a ray scene (ADR 0201)") {
    Traced hd;
    REQUIRE(hd.takes);
    CHECK(hd.renderer->features().ray_traced_shadows);
    const std::array meshes{caster(1, {}), caster(2, {1.0f, 0.0f, 0.0f}), part(3, {})};
    hd.draw(meshes);
    const FrameStats stats = hd.draw(meshes);
    // What casts no shadow isn't in the scene.
    REQUIRE(hd.scene.seen.size() == 2);
    CHECK(hd.scene.seen[0].vertex_stride == sizeof(MeshVertex));
    CHECK(hd.scene.seen[0].index_count == 36);
    CHECK(hd.scene.seen[1].to_world.columns[3].x == 1.0f);
    CHECK(stats.ray_solids == 2);
    CHECK(stats.ray_lights == 1);
    // Nothing reads the sun's shadow map, so the passes are the usual five and the rays' two.
    CHECK(stats.shadow_casters == 0);
    CHECK(hd.target_passes() == 7);
}

TEST_CASE("forward_hd keeps the shadow map for what rays say nothing about") {
    Traced hd;
    std::array meshes{caster(1, {}), part(2, {})};
    meshes[1].material.alpha_mode = AlphaMode::Blend;
    hd.draw(meshes);
    const FrameStats stats = hd.draw(meshes);
    CHECK(stats.shadow_casters > 0);
    CHECK(stats.ray_lights == 1);
    CHECK(hd.target_passes() == 8);
}

TEST_CASE("forward_hd draws what rays don't hit into a shadow map of its own") {
    Traced hd;
    std::array meshes{caster(1, {}), caster(2, {})};
    SUBCASE("parts whose shape changes") {
        meshes[1].reshaped = true;
        hd.draw(meshes);
        CHECK(hd.draw(meshes).ray_solids == 1);
    }
    SUBCASE("parts squeezed flat") {
        meshes[1].model = core::scaling({1.0f, 0.0f, 1.0f});
        hd.draw(meshes);
        CHECK(hd.draw(meshes).ray_solids == 1);
    }
    SUBCASE("parts that the scene hasn't built yet") {
        hd.scene.waiting = true;
        hd.draw(meshes);
        CHECK(hd.draw(meshes).ray_solids == 0);
    }
    // The shadow map's pass, which this frame clears nothing in, and that of the others.
    CHECK(hd.target_passes() == 9);
}

TEST_CASE("forward_hd sends rays to the two nearest lamps that cast shadows") {
    Traced hd;
    hd.more.sun.reset();
    std::array<Light, 3> lights{};
    for (std::size_t index = 0; index < lights.size(); ++index) {
        lights[index].type = LightType::Point;
        lights[index].position = {static_cast<float>(index), 1.0f, 0.0f};
        lights[index].range = 5.0f;
        lights[index].intensity = 1.0f;
        lights[index].casts_shadows = true;
    }
    hd.more.lights = lights;
    const std::array meshes{caster(1, {})};
    CHECK(hd.draw(meshes).ray_lights == 2);
    hd.more.lights = std::span(lights).first(1);
    CHECK(hd.draw(meshes).ray_lights == 1);
    // Without a light that casts shadows, there is nothing to trace.
    lights[0].casts_shadows = false;
    const int before = hd.scene.builds;
    CHECK(hd.draw(meshes).ray_lights == 0);
    CHECK(hd.scene.builds == before);
}

TEST_CASE("forward_hd draws shadow maps when there are no rays") {
    const std::array meshes{caster(1, {})};
    SUBCASE("as the frame's scene couldn't be built") {
        Traced hd;
        hd.scene.works = false;
        const FrameStats stats = hd.draw(meshes);
        CHECK(stats.ray_lights == 0);
        CHECK(stats.shadow_casters > 0);
    }
    SUBCASE("as the player's quality has none") {
        Traced hd;
        CHECK(hd.renderer->set_quality(Quality{.ray_traced_shadows = false}));
        const FrameStats stats = hd.draw(meshes);
        CHECK(hd.scene.builds == 0);
        CHECK(stats.shadow_casters > 0);
        CHECK(hd.renderer->features().ray_traced_shadows);
    }
    SUBCASE("as the project has turned them off") {
        const Traced hd("[renderer]\nray_traced_shadows = false\n"
                        "ray_traced_reflections = false\nray_traced_light = false\n");
        CHECK_FALSE(hd.takes);
        CHECK_FALSE(hd.renderer->features().ray_traced_shadows);
    }
}

TEST_CASE("forward_hd refuses settings for rays that make no sense") {
    for (const std::string_view setting :
         {"ray_traced_shadows = 1", "ray_traced_sun_size = 30.0", "ray_traced_lamp_radius = -1.0",
          "ray_traced_shadow_rays = 0", "ray_traced_light = 1", "ray_traced_light_rays = 9",
          "ray_traced_reflection_roughness = 0.0"}) {
        CAPTURE(setting);
        CHECK_FALSE(
            Hd(std::string("[renderer]\n") + std::string(setting) + "\n").started.has_value());
    }
}

TEST_CASE("forward_hd finds reflections and light between surfaces by rays (ADR 0202)") {
    Traced hd(k_no_bloom);
    REQUIRE(hd.takes);
    CHECK(hd.renderer->features().ray_traced_reflections);
    CHECK(hd.renderer->features().ray_traced_light);
    std::array meshes{caster(1, {}), part(2, {}), part(3, {})};
    meshes[1].material.base_color = {0.5f, 0.25f, 0.125f, 1.0f};
    meshes[1].material.emissive = {1.0f, 2.0f, 3.0f};
    meshes[1].material.roughness = 0.75f;
    meshes[2].material.alpha_mode = AlphaMode::Blend;
    hd.draw(meshes);
    FrameStats stats = hd.draw(meshes);
    CHECK(stats.ray_reflections);
    CHECK(stats.ray_light);
    CHECK(stats.ray_lights == 1);
    // What casts no shadow is seen all the same, by the rays that look for what is seen.
    REQUIRE(hd.scene.seen.size() == 2);
    CHECK(hd.scene.seen[0].mask == 3);
    CHECK(hd.scene.seen[1].mask == 2);
    CHECK(hd.scene.seen[1].values[1] == 0.25f);
    CHECK(hd.scene.seen[1].values[6] == 3.0f);
    CHECK(hd.scene.seen[1].values[9] == 0.75f);
    // The usual five, the shadow map for what blends and its rays' two, the last scene's, and
    // theirs: the surfaces, two for reflections, six for the light and one for both.
    const auto all = hd.target_passes();
    CHECK(all == 19);

    SUBCASE("without reflections") {
        CHECK(hd.renderer->set_quality(Quality{.ray_traced_reflections = false}));
        hd.draw(meshes);
        stats = hd.draw(meshes);
        CHECK_FALSE(stats.ray_reflections);
        CHECK(stats.ray_light);
        CHECK(hd.target_passes() == all - 3);
    }
    SUBCASE("without the light") {
        CHECK(hd.renderer->set_quality(Quality{.ray_traced_light = false}));
        hd.draw(meshes);
        stats = hd.draw(meshes);
        CHECK(stats.ray_reflections);
        CHECK_FALSE(stats.ray_light);
        CHECK(hd.target_passes() == all - 6);
    }
    SUBCASE("without a light that casts shadows") {
        hd.more.sun.reset();
        stats = hd.draw(meshes);
        CHECK(stats.ray_light);
        CHECK(stats.ray_lights == 0);
    }
    SUBCASE("without a scene, as it couldn't be built") {
        hd.scene.works = false;
        stats = hd.draw(meshes);
        CHECK_FALSE(stats.ray_reflections);
        CHECK_FALSE(stats.ray_light);
    }
}

TEST_CASE("forward_hd lets rays through the holes of parts that are cut out") {
    Traced hd;
    std::array meshes{caster(1, {}), caster(2, {})};
    meshes[1].material.alpha_mode = AlphaMode::Mask;
    meshes[1].material.alpha_cutoff = 0.4f;
    hd.draw(meshes);
    CHECK(hd.draw(meshes).ray_solids == 2);
    CHECK_FALSE(hd.scene.seen[0].has_holes);
    CHECK(hd.scene.seen[1].has_holes);
    CHECK(hd.scene.seen[1].values[7] == 0.4f);
    // No shadow map.
    CHECK(hd.target_passes() == 7);
}

TEST_CASE("forward_hd moves characters for rays to hit (ADR 0202)") {
    Traced hd;
    const std::vector<Mat4> pose(3, core::translation({1.0f, 0.0f, 0.0f}));
    // Two parts of one character, and a face whose shape changes.
    std::array meshes{caster(1, {}), caster(2, {}), caster(3, {})};
    for (MeshDraw& mesh : meshes) {
        mesh.vertex_count = 130;
    }
    meshes[0].joint_matrices = pose;
    meshes[1].joint_matrices = pose;
    meshes[2].reshaped = true;
    const auto dispatches = [&hd] {
        return std::ranges::count_if(hd.state.calls, [](const std::string& call) {
            return call.starts_with("dispatch ") && call.ends_with(" 3x1x1");
        });
    };
    hd.state.calls.clear();
    CHECK(hd.draw(meshes).ray_solids == 3);
    CHECK(dispatches() == 2);
    REQUIRE(hd.scene.seen.size() == 3);
    CHECK(hd.scene.seen[0].changes);
    CHECK(hd.scene.seen[0].vertex_stride == 48);
    CHECK(hd.scene.seen[0].vertices == hd.scene.seen[1].vertices);
    const rhi::BufferHandle kept = hd.scene.seen[0].vertices;
    hd.draw(meshes);
    CHECK(hd.scene.seen[0].vertices == kept);
    // A face that has stopped changing still isn't where its model has it.
    meshes[2].reshaped = false;
    hd.draw(meshes);
    CHECK(hd.scene.seen[2].changes);
}

TEST_CASE("forward_hd shows a picture made between two frames before the second") {
    FakeGenerator generator;
    Hd hd(k_no_bloom, k_all_targets, nullptr, false, false, &generator, true);
    REQUIRE(hd.takes_generator);
    CHECK(hd.renderer->features().frame_generation);
    CHECK(hd.state.uses_pairs);
    const std::array meshes{part(1, {})};
    const auto seconds = [&] { return std::ranges::count(hd.state.calls, "second_picture"); };

    // Nothing before the first frame.
    CHECK_FALSE(hd.draw(meshes).generated);
    CHECK(seconds() == 0);
    CHECK(hd.state.color_clears.size() >= 1);
    REQUIRE(generator.frames.size() == 1);
    CHECK(generator.frames[0].starts_over);
    CHECK_FALSE(generator.frames[0].last_color.is_valid());

    CHECK(hd.draw(meshes).generated);
    CHECK(seconds() == 1);
    REQUIRE(generator.frames.size() == 2);
    CHECK(generator.frames[1].size == k_size);
    CHECK(generator.frames[1].scene_size == k_size);
    CHECK(generator.frames[1].depth.is_valid());
    CHECK(generator.frames[1].motion.is_valid());
    CHECK(generator.frames[1].last_color.is_valid());
    REQUIRE(generator.targets.size() == 1);
    CHECK_FALSE(generator.targets[0].has_value());

    SUBCASE("a color filter goes over both") {
        hd.more.color_filter = Mat4{};
        CHECK(hd.draw(meshes).generated);
        CHECK(generator.targets.back() == rhi::TextureFormat::Rgba8Srgb);
    }
    SUBCASE("a camera that jumps starts over") {
        CHECK_FALSE(hd.draw(meshes, Vec3{50.0f, 0.0f, 5.0f}).generated);
        CHECK(generator.frames.back().starts_over);
        CHECK(hd.draw(meshes, Vec3{50.0f, 0.0f, 5.0f}).generated);
    }
    SUBCASE("a lower quality leaves it out, and one that has it again starts over") {
        Quality quality;
        quality.frame_generation = false;
        CHECK(hd.renderer->set_quality(quality));
        CHECK_FALSE(hd.state.uses_pairs);
        CHECK_FALSE(hd.draw(meshes).generated);
        CHECK(generator.frames.size() == 2);
        CHECK(hd.renderer->set_quality(Quality{}));
        CHECK(hd.state.uses_pairs);
        CHECK_FALSE(hd.draw(meshes).generated);
        CHECK(hd.draw(meshes).generated);
    }
    SUBCASE("the frame is shown alone when the window gets no second picture") {
        hd.state.uses_pairs = false;
        CHECK_FALSE(hd.draw(meshes).generated);
        CHECK(seconds() == 1);
    }
    SUBCASE("nothing is made for a window that can't show it") {
        hd.state.shows_pairs = false;
        CHECK_FALSE(hd.draw(meshes).generated);
        CHECK(generator.frames.size() == 2);
    }
}

TEST_CASE("forward_hd counts the interface and lines once, though both pictures have them") {
    FakeGenerator generator;
    Hd hd(k_no_bloom, k_all_targets, nullptr, false, false, &generator, true);
    const std::array lines{LineVertex{}, LineVertex{}};
    hd.more.lines = lines;
    const std::array meshes{part(1, {})};
    CHECK(hd.draw(meshes).lines == 1);
    const FrameStats stats = hd.draw(meshes);
    CHECK(stats.generated);
    CHECK(stats.lines == 1);
}

TEST_CASE("forward_hd takes a generator only where its pictures can be shown") {
    FakeGenerator generator;
    const Hd hd(k_no_bloom, k_all_targets, nullptr, false, false, &generator, false);
    CHECK_FALSE(hd.takes_generator);
    CHECK_FALSE(hd.renderer->features().frame_generation);

    // Or to show nothing but them, on any device.
    Hd only("[renderer]\nbloom = false\nonly_generated_frames = true\n", k_all_targets, nullptr,
            false, false, &generator, false);
    REQUIRE(only.takes_generator);
    const std::array meshes{part(1, {})};
    CHECK_FALSE(only.draw(meshes).generated);
    CHECK(only.draw(meshes).generated);
    CHECK(std::ranges::count(only.state.calls, "second_picture") == 0);
}

TEST_CASE(
    "forward_hd loads the newer form of shaders that trace rays or draw clusters (ADR 0205)") {
    Hd hd(k_only_ray_shadows, k_all_targets, nullptr, false, true);
    FakeRayScene scene;
    REQUIRE(hd.renderer->set_ray_scene(scene));
    hd.state.newer_suffix = ".newer";
    std::vector<std::string> files;
    REQUIRE(hd.renderer
                ->load_shaders([&](std::string_view file) -> core::Result<std::vector<std::byte>> {
                    files.emplace_back(file);
                    return std::vector<std::byte>(4);
                })
                .has_value());
    const auto read = [&](std::string_view file) {
        return std::ranges::any_of(files,
                                   [&](const std::string& each) { return each.ends_with(file); });
    };
    CHECK(read("hd_shadow_rays.frag.newer"));
    CHECK_FALSE(read("hd_shadow_rays.frag.fake"));
    // Those that clusters' mesh shaders are paired with are read in both forms.
    CHECK(read("hd_forward.frag.newer"));
    CHECK(read("hd_forward.frag.fake"));
    CHECK(read("hd_prepass.vert.fake"));
    CHECK_FALSE(read("hd_prepass.vert.newer"));
    CHECK_FALSE(read("hd_tonemap.frag.newer"));
}
