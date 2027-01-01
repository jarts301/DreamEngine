#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/module_registry.h"
#include "dream/renderer/scene_renderer.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_renderer_forward(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::renderer;
using namespace dream::renderer::tests;
using core::Vec3;
using core::Vec4;
using doctest::Approx;

namespace {

using Calls = std::vector<std::string>;

constexpr platform::SurfaceSize k_size{800, 600};

// The renderer's shader files, as the build makes them for the fake device, less any in `missing`.
struct ShaderFiles {
    std::set<std::string> missing;
    int reads = 0;
    // The parameters of every material shader, as the build records them.
    std::string parameters = "size = 20\n"
                             "[parameters.strength]\noffset = 0\ncomponents = 1\ndefault = [0.5]\n"
                             "[parameters.tip]\noffset = 16\ncomponents = 1\ndefault = [2.0]\n";

    FileReader reader() {
        return [this](std::string_view path) -> core::Result<std::vector<std::byte>> {
            ++reads;
            if (path.ends_with("/parameters.fake.toml") && !missing.contains(std::string(path))) {
                const auto bytes = std::as_bytes(std::span(parameters));
                return std::vector<std::byte>(bytes.begin(), bytes.end());
            }
            if (!path.starts_with("assets:/shaders/") || !path.ends_with(".fake") ||
                missing.contains(std::string(path))) {
                return core::Error{core::ErrorCode::NotFound,
                                   std::format("'{}' does not exist", path)};
            }
            return std::vector<std::byte>(4);
        };
    }
};

core::Result<std::unique_ptr<SceneRenderer>> make(std::string_view config_text) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_renderer_forward(registry).has_value());
    const core::Config config = core::Config::parse(config_text).value();
    const std::vector<std::string> preference{"forward"};
    auto created = registry.create<SceneRenderer>(preference, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

// A started forward renderer with its shaders, on a device that records what it is told.
struct Fixture {
    FakeDeviceState state;
    FakeDevice device{state};
    ShaderFiles files;
    std::unique_ptr<SceneRenderer> renderer;

    void start(std::string_view config = "") {
        renderer = make(config).value();
        REQUIRE(renderer->start(device).has_value());
        REQUIRE(renderer->load_shaders(files.reader()).has_value());
    }

    // Records one frame and returns the calls it made.
    Calls draw(const Frame& frame, FrameStats* stats = nullptr) {
        state.calls.clear();
        rhi::CommandList* const commands = device.begin_frame().value();
        REQUIRE(commands != nullptr);
        const FrameStats drawn = renderer->render(*commands, frame);
        REQUIRE(device.end_frame().has_value());
        if (stats != nullptr) {
            *stats = drawn;
        }
        return state.calls;
    }
};

// A camera at `eye` looking at the origin.
View view_from(Vec3 eye) {
    const core::Mat4 projection = core::perspective(core::radians(60.0f), 800.0f / 600.0f, 0.1f,
                                                    100.0f);
    return View{.view_projection = projection * core::look_at(eye, Vec3{}, Vec3{0.0f, 1.0f, 0.0f}),
                .eye = eye,
                .z_near = 0.1f,
                .z_far = 100.0f};
}

MeshDraw mesh(std::uint32_t first_index, std::uint32_t texture = 0) {
    return MeshDraw{.vertices = rhi::BufferHandle{.index = 1, .generation = 1},
                    .indices = rhi::BufferHandle{.index = 2, .generation = 1},
                    .first_index = first_index,
                    .index_count = 3,
                    .material = MeshMaterial{
                        .base_color_texture = texture != 0
                                                  ? rhi::TextureHandle{.index = texture,
                                                                       .generation = 1}
                                                  : rhi::TextureHandle{}}};
}

// Draws, uniforms and the textures bound at slot 0, which the base color and the interface use.
Calls only_drawing(const Calls& calls) {
    Calls result;
    for (const std::string& call : calls) {
        if (call.starts_with("draw") || call == "uniforms" ||
            (call.starts_with("bind_texture") && call.find(" at ") == std::string::npos)) {
            result.push_back(call);
        }
    }
    return result;
}

std::ptrdiff_t first(const Calls& calls, std::string_view prefix) {
    return std::ranges::find_if(calls, [&](const std::string& c) { return c.starts_with(prefix); }) -
           calls.begin();
}

// One quad per command.
ui::DrawList quads(std::vector<ui::DrawCommand> commands) {
    ui::DrawList list;
    for (ui::DrawCommand& command : commands) {
        const auto base = static_cast<std::uint32_t>(list.vertices.size());
        list.vertices.resize(list.vertices.size() + 4);
        command.first_index = static_cast<std::uint32_t>(list.indices.size());
        command.index_count = 6;
        for (const std::uint32_t index : {0u, 1u, 2u, 2u, 1u, 3u}) {
            list.indices.push_back(base + index);
        }
        list.commands.push_back(command);
    }
    return list;
}

std::string described(FakeDeviceState& state, std::string_view config) {
    FakeDevice device(state);
    auto renderer = make(config).value();
    const core::Result<void> started = renderer->start(device);
    return started.has_value() ? std::string(renderer->describe())
                               : "error: " + started.error().message;
}

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("The forward renderer picks an HDR format the device draws into") {
    FakeDeviceState state;
    const auto describe = [&](std::string_view config) { return described(state, config); };

    // Neither float format: straight to the window.
    CHECK(contains(describe(""), "without HDR"));

    state.render_target_formats = {rhi::TextureFormat::Rgba16Float,
                                   rhi::TextureFormat::Depth32Float};
    CHECK(contains(describe(""), "RGBA16 float"));

    // The smaller format wins where both work.
    state.render_target_formats.push_back(rhi::TextureFormat::Rg11B10Float);
    CHECK(contains(describe(""), "R11G11B10 float, with PBR Neutral tone mapping"));
    CHECK(contains(describe("[renderer]\nhdr = \"rgba16f\""), "RGBA16 float"));
    CHECK(contains(describe("[renderer]\nhdr = \"off\""), "without HDR"));
    CHECK(contains(describe("[renderer]\ntone_mapping = \"none\""), "with no tone mapping"));

    // Without a depth target to go with it, there is no HDR.
    state.render_target_formats = {rhi::TextureFormat::Rg11B10Float};
    CHECK(contains(describe(""), "without HDR"));

    CHECK(contains(describe("[renderer]\nhdr = \"yes\""), "error: Setting 'renderer.hdr'"));
    CHECK(contains(describe("[renderer]\ntone_mapping = \"filmic\""), "error:"));
    CHECK(contains(describe("[renderer]\nexposure = 0.0"), "error:"));
    CHECK_FALSE(contains(describe("[renderer]\nexposure = 2.5"), "error:"));
}

TEST_CASE("The forward renderer gives shadows per device, unless it can't draw depth") {
    FakeDeviceState state;
    const auto describe = [&](std::string_view config) { return described(state, config); };

    CHECK(contains(describe(""), "shadows are off"));
    CHECK(contains(describe("[renderer.shadows]\nmode = \"on\""), "shadows are off"));

    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
#if defined(__ANDROID__)
    // Phones with at least 4 GB, such as every phone these tests run on.
    CHECK(contains(describe(""), "3 cascades of 1024x1024, reaching 40"));
#else
    CHECK(contains(describe(""), "4 cascades of 2048x2048, reaching 40"));
#endif
    CHECK(contains(describe("[renderer.shadows]\nresolution = 1024"), "of 1024x1024"));
    CHECK(contains(describe("[renderer.shadows]\nmode = \"off\""), "shadows are off"));
    CHECK(contains(describe("[renderer.shadows]\ncascades = 2"), "2 cascades"));
    CHECK(contains(describe("[renderer.shadows]\ndistance = 25.0"), "reaching 25"));

    CHECK(contains(describe("[renderer.shadows]\ncascades = 5"), "error:"));
    CHECK(contains(describe("[renderer.shadows]\nmode = \"maybe\""), "error:"));
    CHECK(contains(describe("[renderer.shadows]\nresolution = 100"), "error:"));
    CHECK(contains(describe("[renderer.shadows]\ndistance = 0.5"), "error:"));

    // Spot lights' shadows (ADR 0059).
#if defined(__ANDROID__)
    CHECK(contains(describe(""), "up to 4 spot lights' of 512x512"));
#else
    CHECK(contains(describe(""), "up to 4 spot lights' of 1024x1024"));
#endif
    CHECK(contains(describe("[renderer.shadows]\nspot_lights = 2\nspot_resolution = 256"),
                   "up to 2 spot lights' of 256x256"));
    CHECK(contains(describe("[renderer.shadows]\nspot_lights = 0"), "none from spot lights"));
    CHECK(contains(describe("[renderer.shadows]\nspot_lights = 9"), "error:"));
    CHECK(contains(describe("[renderer.shadows]\nspot_lights = \"yes\""), "error:"));
    CHECK(contains(describe("[renderer.shadows]\nspot_resolution = 100"), "error:"));

    // Point lights' shadows (ADR 0060).
#if defined(__ANDROID__)
    CHECK(contains(describe(""), "up to 2 point lights' of six 256x256"));
#else
    CHECK(contains(describe(""), "up to 2 point lights' of six 512x512"));
#endif
    CHECK(contains(describe("[renderer.shadows]\npoint_lights = 0"), "none from point lights"));
    CHECK(contains(describe("[renderer.shadows]\npoint_lights = 5"), "error:"));
    CHECK(contains(describe("[renderer.shadows]\npoint_resolution = 32"), "error:"));

    // How many samples a pixel takes of a light's shadow (ADR 0062).
#if defined(__ANDROID__)
    CHECK(contains(describe(""), "read with 4 samples a pixel"));
#else
    CHECK(contains(describe(""), "read with 9 samples a pixel"));
#endif
    CHECK(contains(describe("[renderer.shadows]\nlight_samples = 1"), "read with one sample"));
    CHECK(contains(describe("[renderer.shadows]\nlight_samples = 4"), "read with 4 samples"));
    CHECK(contains(describe("[renderer.shadows]\nlight_samples = 2"), "error:"));
    CHECK(contains(describe("[renderer.shadows]\nlight_samples = \"soft\""), "error:"));

    // And of the sun's (ADR 0077).
#if defined(__ANDROID__)
    CHECK(contains(describe(""), "camera, read with 4 samples a pixel"));
#else
    CHECK(contains(describe(""), "camera, read with 9 samples a pixel"));
#endif
    CHECK(contains(describe("[renderer.shadows]\nsun_samples = 1"), "camera, read with one sample"));
    CHECK(contains(describe("[renderer.shadows]\nsun_samples = 4"), "camera, read with 4 samples"));
    CHECK(contains(describe("[renderer.shadows]\nsun_samples = 3"), "error:"));
}

TEST_CASE("The forward renderer explains what's wrong when its shaders are missing") {
    Fixture fixture;
    fixture.start();

    // A failed reload keeps the shaders it had, so frames still draw.
    fixture.files.missing.insert("assets:/shaders/forward.vert.fake");
    const core::Result<void> reloaded = fixture.renderer->load_shaders(fixture.files.reader());
    REQUIRE_FALSE(reloaded.has_value());
    CHECK(contains(reloaded.error().message, "forward.vert.fake"));
    CHECK(contains(reloaded.error().message, "renderer module"));

    const std::array meshes{mesh(0)};
    const Calls calls = fixture.draw(Frame{.size = k_size, .view = view_from({0, 0, 5}),
                                           .meshes = meshes});
    CHECK(std::ranges::count(calls, "draw 0+3 x1") == 1);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws each part, with its texture") {
    start();
    const std::array meshes{mesh(0), mesh(3), mesh(0, 7)};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    CHECK(stats.draws == 3);
    CHECK(stats.draw_calls == 3);
    // Uniforms are set once for the frame, and white is bound for untextured parts. Parts are
    // drawn grouped by what they draw, not in the order given.
    CHECK(only_drawing(calls) == Calls{"uniforms", "bind_texture 0", "draw 0+3 x1",
                                       "bind_texture 7", "draw 0+3 x1", "bind_texture 0",
                                       "draw 3+3 x1"});
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer only clears the screen without a view") {
    start();
    const std::array meshes{mesh(0)};
    const std::array<LineVertex, 2> lines{};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .meshes = meshes, .lines = lines}, &stats);

    CHECK(stats.draws == 0);
    CHECK(stats.lines == 0);
    CHECK(only_drawing(calls).empty());
    CHECK(first(calls, "vertices") == static_cast<std::ptrdiff_t>(calls.size()));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer sends the camera position and the way to the light") {
    start();
    const std::array meshes{mesh(0)};
    draw(Frame{.size = k_size,
               .view = view_from({1.0f, 2.0f, 3.0f}),
               .sun = Sunlight{.direction = Vec3{0.0f, -2.0f, 0.0f}, .ambient = 0.5f},
               .meshes = meshes});

    // The layout of FrameUniforms: a matrix, then three vectors.
    REQUIRE(state.last_uniforms.size() >= 112);
    std::array<float, 12> vectors{};
    std::memcpy(vectors.data(), state.last_uniforms.data() + 64, sizeof(vectors));
    CHECK(vectors[0] == Approx(1.0f));
    CHECK(vectors[2] == Approx(3.0f));
    CHECK(vectors[5] == Approx(1.0f));
    CHECK(vectors[11] == Approx(0.5f));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws the scene in HDR, then tone-maps it") {
    state.render_target_formats = {rhi::TextureFormat::Rg11B10Float,
                                   rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"off\"");
    const std::array meshes{mesh(0)};
    const Calls calls = draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});

    // A color and a depth target the size of the surface.
    std::vector<rhi::TextureFormat> targets;
    for (const rhi::TextureDesc& desc : state.textures) {
        if (desc.render_target && desc.width == k_size.width && desc.height == k_size.height) {
            targets.push_back(desc.format);
        }
    }
    CHECK(targets == std::vector{rhi::TextureFormat::Rg11B10Float,
                                 rhi::TextureFormat::Depth32Float});

    // The model is drawn in the pass into the targets, and the tone mapping reads the color target
    // in slot 1 afterwards, where the scene's pass read the lights.
    const auto pass = first(calls, "render_targets");
    const auto model = first(calls, "draw 0+3");
    REQUIRE(pass < static_cast<std::ptrdiff_t>(calls.size()));
    CHECK(pass < model);
    const auto read = std::find_if(calls.begin() + model, calls.end(),
                                   [](const std::string& c) { return c.ends_with(" at 1"); });
    REQUIRE(read != calls.end());

    // The targets are kept while the size stays.
    const auto made = state.textures.size();
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
    CHECK(state.textures.size() == made);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws a filtered frame aside, then onto the window") {
    state.render_target_formats = {rhi::TextureFormat::Rg11B10Float,
                                   rhi::TextureFormat::Depth32Float};
    start();
    const std::array meshes{mesh(0)};
    Frame frame{.size = k_size, .view = view_from(Vec3{0.0f, 2.0f, 5.0f}), .meshes = meshes};
    const std::size_t pipelines = state.pipelines.size();
    const Calls plain = draw(frame);
    // A frame without a filter makes and draws nothing for one.
    CHECK(state.pipelines.size() == pipelines);

    frame.color_filter = core::Mat4{};
    const Calls filtered = draw(frame);
    CHECK(std::ranges::count(filtered, "render_targets") ==
          std::ranges::count(plain, "render_targets") + 1);
    REQUIRE(state.pipelines.size() > pipelines);
    for (std::size_t twin = pipelines; twin < state.pipelines.size(); ++twin) {
        CHECK(state.pipelines[twin].color_target == rhi::TextureFormat::Rgba8Srgb);
        CHECK_FALSE(state.pipelines[twin].depth_target.has_value());
    }

    // Kept for the next frame, and drawn straight into the window again without the filter.
    const std::size_t with_twins = state.pipelines.size();
    const std::size_t textures = state.textures.size();
    draw(frame);
    CHECK(state.pipelines.size() == with_twins);
    CHECK(state.textures.size() == textures);
    frame.color_filter.reset();
    CHECK(std::ranges::count(draw(frame), "render_targets") ==
          std::ranges::count(plain, "render_targets"));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws less for a lower quality, and no new pipeline") {
    state.render_target_formats = {rhi::TextureFormat::Rg11B10Float,
                                   rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 4\nresolution = 2048");
    const std::array meshes{mesh(0)};
    const Frame frame{.size = k_size,
                      .view = view_from({0, 3, 8}),
                      .sun = Sunlight{},
                      .meshes = meshes};
    draw(frame);
    const std::size_t pipelines = state.pipelines.size();
    const auto largest_depth = [&] {
        std::uint32_t width = 0;
        for (const rhi::TextureDesc& desc : state.textures) {
            if (desc.render_target && desc.format == rhi::TextureFormat::Depth32Float) {
                width = std::max(width, desc.width);
            }
        }
        return width;
    };
    const auto color_targets = [&] {
        return std::ranges::count_if(state.textures, [](const rhi::TextureDesc& desc) {
            return desc.render_target && desc.format == rhi::TextureFormat::Rg11B10Float;
        });
    };
    CHECK(largest_depth() == 4096);

    // Half the size, without bloom's images, and with a shadow map of two cascades of 512.
    state.textures.clear();
    REQUIRE(renderer->set_quality(Quality{.render_scale = 0.5f,
                                          .max_shadow_resolution = 512,
                                          .max_shadow_cascades = 2,
                                          .max_shadow_samples = 1,
                                          .max_shadowed_lights = 0,
                                          .bloom = false}));
    FrameStats stats;
    draw(frame, &stats);
    CHECK(stats.shadow_casters == 2);
    CHECK(largest_depth() == 1024);
    CHECK(color_targets() == 1);
    CHECK(std::ranges::any_of(state.textures, [](const rhi::TextureDesc& desc) {
        return desc.width == k_size.width / 2 && desc.height == k_size.height / 2;
    }));

    // The same again makes nothing.
    state.textures.clear();
    REQUIRE(renderer->set_quality(Quality{.render_scale = 0.5f,
                                          .max_shadow_resolution = 512,
                                          .max_shadow_cascades = 2,
                                          .max_shadow_samples = 1,
                                          .max_shadowed_lights = 0,
                                          .bloom = false}));
    draw(frame);
    CHECK(state.textures.empty());

    // Without shadows at all, the scene is still drawn.
    REQUIRE(renderer->set_quality(Quality{.max_shadow_resolution = 0}));
    draw(frame, &stats);
    CHECK(stats.shadow_casters == 0);
    CHECK(stats.draws == 1);

    // Back to the project's settings in full.
    state.textures.clear();
    REQUIRE(renderer->set_quality(Quality{}));
    draw(frame, &stats);
    CHECK(stats.shadow_casters == 4);
    CHECK(largest_depth() == 4096);
    CHECK(state.pipelines.size() == pipelines);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer filters a frame without HDR, with its depth") {
    start("[renderer]\nhdr = \"off\"");
    const std::array meshes{mesh(0)};
    const std::size_t pipelines = state.pipelines.size();
    draw(Frame{.size = k_size,
               .view = view_from(Vec3{0.0f, 2.0f, 5.0f}),
               .meshes = meshes,
               .color_filter = core::Mat4{}});
    REQUIRE(state.pipelines.size() > pipelines);
    for (std::size_t twin = pipelines; twin < state.pipelines.size(); ++twin) {
        CHECK(state.pipelines[twin].color_target == rhi::TextureFormat::Rgba8Srgb);
        CHECK(state.pipelines[twin].depth_target == rhi::TextureFormat::Depth32Float);
    }
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws shadow casters into the shadow map first") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 4\nresolution = 2048");
    std::array meshes{mesh(0), mesh(3), mesh(0)};
    meshes[2].casts_shadows = false;
    FrameStats stats;
    const Calls calls = draw(
        Frame{.size = k_size, .view = view_from({0, 3, 8}), .sun = Sunlight{}, .meshes = meshes},
        &stats);

    // Both casters go into each of the four cascades, and every part is drawn.
    CHECK(stats.shadow_casters == 2 * 4);
    CHECK(stats.draws == 3);

    // The shadow pass comes first, a cell of the atlas at a time, then the scene reads the map in
    // the shadow slot.
    const auto shadow_pass = first(calls, "render_targets");
    const auto shadow_read =
        std::ranges::find_if(calls, [](const std::string& c) { return c.ends_with(" at 2"); }) -
        calls.begin();
    REQUIRE(shadow_pass < static_cast<std::ptrdiff_t>(calls.size()));
    REQUIRE(shadow_read < static_cast<std::ptrdiff_t>(calls.size()));
    CHECK(shadow_pass < shadow_read);
    CHECK(std::ranges::count(calls, "scissor 2048 2048 2048 2048") == 1);

    // The cascades; below them a row of four spot lights' squares of 1024 (ADR 0059); and below
    // those two rows of eight squares of 512, for two point lights' six each (ADR 0060).
    const auto shadow_map = std::ranges::find_if(state.textures, [](const auto& desc) {
        return desc.render_target && desc.format == rhi::TextureFormat::Depth32Float &&
               desc.width == 4096 && desc.height == 4096 + 1024 + 2 * 512;
    });
    CHECK(shadow_map != state.textures.end());
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws no shadows for a light that casts none") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start();
    const std::array meshes{mesh(0)};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .view = view_from({0, 3, 8}),
                                   .sun = Sunlight{.casts_shadows = false},
                                   .meshes = meshes},
                             &stats);

    CHECK(stats.shadow_casters == 0);
    CHECK(std::ranges::find(calls, "render_targets") == calls.end());
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws debug lines once, after the models") {
    start();
    const std::array meshes{mesh(0)};
    const std::vector<LineVertex> lines(26);
    FrameStats stats;
    const Calls calls = draw(
        Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes, .lines = lines},
        &stats);

    CHECK(stats.lines == 13);
    CHECK(std::ranges::count(calls, "vertices 26") == 1);
    CHECK(first(calls, "draw 0+3") < first(calls, "vertices 26"));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws interface layers with their textures and clips") {
    start();
    const ui::DrawList list =
        quads({ui::DrawCommand{.texture = 1, .clip = ui::ClipRect{10, 20, 30, 40}},
               ui::DrawCommand{}});
    const ui::DrawList empty;
    const std::array layers{UiLayer{.list = &list, .offset = core::Vec2{20.0f, 100.0f}},
                            UiLayer{.list = &empty}};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .ui_layers = layers,
                                   .ui_texture =
                                       [](ui::TextureId id) {
                                           return id == 1 ? rhi::TextureHandle{.index = 5,
                                                                               .generation = 1}
                                                          : rhi::TextureHandle{};
                                       }},
                             &stats);

    CHECK(stats.ui_commands == 2);
    CHECK(first(calls, std::format("geometry {} 12", 8 * sizeof(ui::Vertex))) <
          static_cast<std::ptrdiff_t>(calls.size()));
    // The clip moves with the layer, and is lifted for the next command.
    CHECK(only_drawing(calls) == Calls{"bind_texture 5", "draw 0+6", "bind_texture 0", "draw 6+6"});
    CHECK(std::ranges::count(calls, "scissor 30 120 30 40") == 1);
    const auto last_scissor = std::find_if(calls.rbegin(), calls.rend(), [](const std::string& call) {
        return call.starts_with("scissor");
    });
    REQUIRE(last_scissor != calls.rend());
    CHECK(*last_scissor == "scissor off");
}

namespace {

// A part one unit across around its origin, moved to `position`.
MeshDraw box_part(Vec3 position) {
    MeshDraw part = mesh(0);
    part.model = core::translation(position);
    part.bounds.add(Vec3{-0.5f, -0.5f, -0.5f});
    part.bounds.add(Vec3{0.5f, 0.5f, 0.5f});
    return part;
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "The forward renderer skips parts out of the camera's view") {
    start();
    // In view, behind the camera, and far off to the side.
    const std::array meshes{box_part(Vec3{0.0f, 0.0f, 0.0f}), box_part(Vec3{0.0f, 0.0f, 20.0f}),
                            box_part(Vec3{60.0f, 0.0f, 0.0f}), mesh(3)};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    // The part without bounds is always drawn.
    CHECK(stats.draws == 2);
    CHECK(stats.culled == 2);
    CHECK(std::ranges::count(calls, "draw 0+3 x1") == 1);
    CHECK(std::ranges::count(calls, "draw 3+3 x1") == 1);
    CHECK(contains(std::string(renderer->describe()), "parts out of view are skipped"));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws only the shadows of parts out of sight") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024");
    std::array meshes{box_part(Vec3{0.0f, 0.0f, 0.0f}), box_part(Vec3{1.0f, 0.0f, 0.0f})};
    const auto drawn = [&] {
        FrameStats stats;
        draw(
            Frame{
                .size = k_size, .view = view_from({0, 3, 8}), .sun = Sunlight{}, .meshes = meshes},
            &stats);
        return stats;
    };
    const FrameStats both = drawn();
    CHECK(both.draws == 2);
    meshes[1].in_sight = false;
    const FrameStats one = drawn();
    CHECK(one.draws == 1);
    CHECK(one.culled == 1);
    CHECK(one.shadow_casters == both.shadow_casters);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws everything with culling off") {
    start("[renderer]\nculling = false");
    const std::array meshes{box_part(Vec3{0.0f, 0.0f, 0.0f}), box_part(Vec3{0.0f, 0.0f, 20.0f})};
    FrameStats stats;
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    CHECK(stats.draws == 2);
    CHECK(stats.culled == 0);
    CHECK(contains(std::string(renderer->describe()), "culling is off"));
    CHECK(contains(described(state, "[renderer]\nculling = \"yes\""), "error:"));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer skips casters outside each shadow cascade") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 4\nresolution = 1024");
    // One in front of the camera, and one far beyond where shadows reach.
    const std::array meshes{box_part(Vec3{0.0f, 0.0f, 0.0f}), box_part(Vec3{500.0f, 0.0f, 0.0f})};
    FrameStats stats;
    draw(Frame{.size = k_size, .view = view_from({0, 3, 8}), .sun = Sunlight{}, .meshes = meshes},
         &stats);

    // The far one is in no cascade, and the near one in at least one: each is either drawn or
    // skipped in every cascade.
    CHECK(stats.shadow_casters >= 1);
    CHECK(stats.shadow_culled >= 4);
    CHECK(stats.shadow_casters + stats.shadow_culled == 2 * 4);
    CHECK(stats.culled == 1);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws parts that share a mesh as instances of one draw") {
    start();
    std::array meshes{box_part(Vec3{-1.0f, 0.0f, 0.0f}), mesh(3), box_part(Vec3{1.0f, 0.0f, 0.0f})};
    // Other factors don't split a group: they are each instance's.
    meshes[2].material.base_color = Vec4{1.0f, 0.0f, 0.0f, 1.0f};
    meshes[2].material.metallic = 1.0f;
    meshes[2].material.roughness = 0.2f;
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    CHECK(stats.draws == 3);
    CHECK(stats.draw_calls == 2);
    CHECK(std::ranges::count(calls, "draw 0+3 x2") == 1);
    CHECK(std::ranges::count(calls, "draw 3+3 x1") == 1);

    // Each instance's model matrix, normals and material, 160 bytes, in the order given. The last
    // instances bound are the one part drawn alone.
    const auto group = std::ranges::find(calls, "draw 0+3 x2");
    REQUIRE(group != calls.begin());
    CHECK(*std::prev(group) == "instances 320");
    // That part's material factors, after its matrices and color: a default material's.
    REQUIRE(state.last_instances.size() == 160);
    std::array<float, 4> factors{};
    std::memcpy(factors.data(), state.last_instances.data() + 128, sizeof(factors));
    CHECK(factors == std::array{0.0f, 0.5f, 1.0f, 1.0f});
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer tells the shader which textures a part has") {
    start();
    const auto features_of = [&](const MeshMaterial& material) {
        std::array meshes{mesh(0)};
        meshes[0].material = material;
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
        REQUIRE(state.last_instances.size() == 160);
        float features = 0.0f;
        std::memcpy(&features, state.last_instances.data() + 156, sizeof(features));
        return features;
    };
    const rhi::TextureHandle texture{.index = 40, .generation = 1};

    CHECK(features_of(MeshMaterial{}) == 0.0f);
    CHECK(features_of(MeshMaterial{.normal_texture = texture}) == 1.0f);
    CHECK(features_of(MeshMaterial{.metallic_roughness_texture = texture,
                                   .occlusion_texture = texture}) == 6.0f);
    CHECK(features_of(MeshMaterial{.emissive = Vec3{1.0f, 0.0f, 0.0f}}) == 8.0f);
    // A texture with nothing to show is skipped too.
    CHECK(features_of(MeshMaterial{.normal_scale = 0.0f, .normal_texture = texture}) == 0.0f);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer binds a material's textures, or a flat normal map") {
    start();
    std::array meshes{mesh(0), mesh(0)};
    meshes[1].material.normal_texture = rhi::TextureHandle{.index = 40, .generation = 1};
    meshes[1].material.metallic_roughness_texture = rhi::TextureHandle{.index = 41, .generation = 1};
    meshes[1].material.occlusion_texture = rhi::TextureHandle{.index = 42, .generation = 1};
    meshes[1].material.emissive_texture = rhi::TextureHandle{.index = 43, .generation = 1};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    // Different textures make different draws.
    CHECK(stats.draw_calls == 2);
    CHECK(std::ranges::count(calls, "bind_texture 40 at 3") == 1);
    CHECK(std::ranges::count(calls, "bind_texture 41 at 4") == 1);
    CHECK(std::ranges::count(calls, "bind_texture 42 at 5") == 1);
    CHECK(std::ranges::count(calls, "bind_texture 43 at 6") == 1);

    // The part without a normal map gets the renderer's flat one: one linear texel.
    const auto flat = std::ranges::find_if(state.textures, [](const rhi::TextureDesc& desc) {
        return desc.width == 1 && desc.height == 1 &&
               desc.format == rhi::TextureFormat::Rgba8Unorm;
    });
    REQUIRE(flat != state.textures.end());
    const auto flat_index = static_cast<std::size_t>(flat - state.textures.begin()) + 1;
    CHECK(std::ranges::count(calls, std::format("bind_texture {} at 3", flat_index)) == 1);
}

namespace {

// A part with two simpler versions, after its full range: one barely different, one coarse.
MeshDraw part_with_versions(Vec3 position) {
    MeshDraw part = box_part(position);
    static const std::array<MeshLod, 2> versions{
        MeshLod{.first_index = 3, .index_count = 3, .error = 0.001f},
        MeshLod{.first_index = 6, .index_count = 3, .error = 0.1f}};
    part.lods = versions;
    return part;
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws simpler versions of parts small on screen") {
    start();
    // Near the camera, the coarse version would stray by pixels, and far away by less than one.
    const std::array meshes{part_with_versions(Vec3{0.0f, 0.0f, 0.0f}),
                            part_with_versions(Vec3{0.0f, 0.0f, -80.0f})};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    CHECK(stats.simplified == 2);
    CHECK(std::ranges::count(calls, "draw 3+3 x1") == 1);
    CHECK(std::ranges::count(calls, "draw 6+3 x1") == 1);
    CHECK(contains(std::string(renderer->describe()), "simpler versions of parts within 1 pixels"));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws parts in full with lod_error 0") {
    start("[renderer]\nlod_error = 0.0");
    const std::array meshes{part_with_versions(Vec3{0.0f, 0.0f, -80.0f})};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    CHECK(stats.simplified == 0);
    CHECK(std::ranges::count(calls, "draw 0+3 x1") == 1);
    CHECK(contains(described(state, "[renderer]\nlod_error = -1.0"), "error:"));
}

namespace {

// The index of the first lit pipeline made with these settings, as the fake device numbers them.
std::optional<std::uint32_t> pipeline_with(const FakeDeviceState& state, rhi::BlendMode blend,
                                           rhi::CullMode cull, bool fragment_shader = true) {
    for (std::size_t index = 0; index < state.pipelines.size(); ++index) {
        const rhi::PipelineDesc& desc = state.pipelines[index];
        // Lit pipelines draw models, with no depth bias, which the shadow ones have.
        if (desc.blend == blend && desc.cull == cull &&
            desc.fragment_shader.is_valid() == fragment_shader && desc.depth_bias == 0.0f &&
            desc.vertex_stride == sizeof(MeshVertex)) {
            return static_cast<std::uint32_t>(index);
        }
    }
    return std::nullopt;
}

MeshDraw part_with(std::uint32_t first_index, AlphaMode mode, Vec3 position) {
    MeshDraw part = box_part(position);
    part.first_index = first_index;
    part.material.alpha_mode = mode;
    return part;
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws opaque, then cut-out, then blended parts, farthest first") {
    start();
    const std::array meshes{
        part_with(9, AlphaMode::Blend, Vec3{0.0f, 0.0f, 2.0f}),
        part_with(6, AlphaMode::Blend, Vec3{0.0f, 0.0f, -2.0f}),
        part_with(3, AlphaMode::Mask, Vec3{1.0f, 0.0f, 0.0f}),
        part_with(0, AlphaMode::Opaque, Vec3{-1.0f, 0.0f, 0.0f}),
    };
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    CHECK(stats.draws == 4);
    CHECK(stats.blended == 2);
    std::vector<std::string> draws;
    for (const std::string& call : calls) {
        if (call.starts_with("draw ") && call.ends_with(" x1")) {
            draws.push_back(call);
        }
    }
    // The blended part at z = -2 is farther from the camera at z = 5 than the one at z = 2.
    CHECK(draws == std::vector<std::string>{"draw 0+3 x1", "draw 3+3 x1", "draw 6+3 x1",
                                            "draw 9+3 x1"});

    // Blended parts use a premultiplied pipeline that keeps depth as it is.
    const auto blended = pipeline_with(state, rhi::BlendMode::PremultipliedAlpha, rhi::CullMode::Back);
    REQUIRE(blended.has_value());
    CHECK_FALSE(state.pipelines[*blended].depth_write);
    const auto bound = std::ranges::find(calls, std::format("pipeline {}", *blended));
    REQUIRE(bound != calls.end());
    CHECK(bound < std::ranges::find(calls, "draw 6+3 x1"));
    CHECK(std::ranges::find(calls, "draw 3+3 x1") < bound);
}

TEST_CASE_FIXTURE(Fixture, "Blended parts cast no shadow, and cut-out ones cast theirs with their texture") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024");
    std::array meshes{
        part_with(0, AlphaMode::Opaque, Vec3{-1.0f, 0.0f, 0.0f}),
        part_with(3, AlphaMode::Mask, Vec3{1.0f, 0.0f, 0.0f}),
        part_with(6, AlphaMode::Blend, Vec3{0.0f, 0.0f, 1.0f}),
    };
    meshes[1].material.base_color_texture = rhi::TextureHandle{.index = 50, .generation = 1};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .view = view_from({0, 0, 5}),
                                   .sun = Sunlight{},
                                   .meshes = meshes},
                             &stats);

    CHECK(stats.shadow_casters == 2);
    // The cut-out caster's texture is bound before it is drawn into the shadow map.
    const auto texture = std::ranges::find(calls, "bind_texture 50");
    REQUIRE(texture != calls.end());
    CHECK(texture < std::ranges::find(calls, "draw 3+3 x1"));
}

TEST_CASE_FIXTURE(Fixture, "Double-sided parts are drawn without culling, and say so to the shader") {
    start();
    std::array meshes{part_with(0, AlphaMode::Opaque, Vec3{}), part_with(3, AlphaMode::Opaque, Vec3{})};
    meshes[1].material.double_sided = true;
    const Calls calls = draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});

    const auto double_sided = pipeline_with(state, rhi::BlendMode::Opaque, rhi::CullMode::None);
    REQUIRE(double_sided.has_value());
    const auto bound = std::ranges::find(calls, std::format("pipeline {}", *double_sided));
    REQUIRE(bound != calls.end());
    CHECK(bound < std::ranges::find(calls, "draw 3+3 x1"));
    CHECK(std::ranges::find(calls, "draw 0+3 x1") < bound);

    // The last part drawn's features: double-sided (16). Its alpha cutoff rides in the normals.
    REQUIRE(state.last_instances.size() == 160);
    float features = 0.0f;
    float cutoff = 0.0f;
    std::memcpy(&features, state.last_instances.data() + 156, sizeof(features));
    std::memcpy(&cutoff, state.last_instances.data() + 76, sizeof(cutoff));
    CHECK(features == 16.0f);
    CHECK(cutoff == 0.5f);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer writes each pose once and draws skinned parts together") {
    start();
    // Two joints: one in place, one moved by (1, 2, 3); another pose moved by (4, 5, 6).
    const std::array pose_a{core::Mat4{}, core::translation(Vec3{1.0f, 2.0f, 3.0f})};
    const std::array pose_b{core::Mat4{}, core::translation(Vec3{4.0f, 5.0f, 6.0f})};
    // Two characters sharing a mesh, the first with a second part sharing its pose.
    std::array meshes{mesh(0), mesh(0), mesh(0)};
    meshes[0].joint_matrices = pose_a;
    meshes[1].joint_matrices = pose_b;
    meshes[2].joint_matrices = pose_a;
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);

    // Each reads its own joints, so all three are one draw, with no per-draw block.
    CHECK(stats.draws == 3);
    CHECK(stats.skinned == 3);
    CHECK(stats.draw_calls == 1);
    CHECK(std::ranges::count(calls, "draw 0+3 x3") == 1);
    CHECK(std::ranges::none_of(
        calls, [](const std::string& call) { return call.starts_with("draw_uniforms"); }));

    // The two poses, four joints of three texels, in one row below the lights' 32, before any
    // pass.
    const auto joints = std::ranges::find_if(calls, [](const std::string& call) {
        return call.starts_with("update_texture") && call.ends_with(" 32 4096");
    });
    REQUIRE(joints != calls.end());
    CHECK(joints < std::ranges::find(calls, "render_targets"));
    std::array<float, 48> texels{};
    REQUIRE(state.last_texture_update.size() == 4096);
    std::memcpy(texels.data(), state.last_texture_update.data(), sizeof(texels));
    CHECK(texels[3 * 4] == 1.0f); // Pose a's joint 1, row x: (1, 0, 0, 1).
    CHECK(texels[3 * 4 + 3] == 1.0f);
    CHECK(texels[4 * 4 + 3] == 2.0f);
    CHECK(texels[5 * 4 + 3] == 3.0f);
    CHECK(texels[9 * 4 + 3] == 4.0f); // Pose b's joint 1.
    CHECK(texels[10 * 4 + 3] == 5.0f);
    CHECK(texels[11 * 4 + 3] == 6.0f);

    // Each instance's first model column's w is where its pose starts: after the lights' 256 x 32
    // texels, pose a at 0 and pose b at 6.
    REQUIRE(state.last_instances.size() == 3 * 160);
    std::vector<float> starts;
    for (std::size_t instance = 0; instance < 3; ++instance) {
        float start = 0.0f;
        std::memcpy(&start, state.last_instances.data() + instance * 160 + 12, sizeof(start));
        starts.push_back(start);
    }
    std::ranges::sort(starts);
    CHECK(starts == std::vector<float>{8192.0f, 8192.0f, 8198.0f});
}

TEST_CASE_FIXTURE(Fixture, "Skinned parts past renderer.max_skinned_joints aren't drawn") {
    start("[renderer]\nmax_skinned_joints = 256");
    const std::vector<core::Mat4> pose_a(200, core::Mat4{});
    const std::vector<core::Mat4> pose_b(100, core::Mat4{});
    std::array meshes{mesh(0), mesh(0), mesh(3)};
    meshes[0].joint_matrices = pose_a;
    meshes[1].joint_matrices = pose_b;
    FrameStats stats;
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes}, &stats);
    // The second pose finds no room; the part that isn't skinned is drawn as ever.
    CHECK(stats.draws == 2);
    CHECK(stats.skinned == 1);
    // 200 joints of three texels: three rows.
    CHECK(state.last_texture_update.size() == 3 * 4096);

    const auto starts = [&](std::string_view config) {
        return make(config).value()->start(device).has_value();
    };
    CHECK_FALSE(starts("[renderer]\nmax_skinned_joints = 255"));
    CHECK_FALSE(starts("[renderer]\nmax_skinned_joints = 16385"));
    CHECK(starts("[renderer]\nmax_skinned_joints = 16384"));
}

namespace {

// The lights' texture as last updated, as floats.
std::vector<float> light_texels(const FakeDeviceState& state) {
    std::vector<float> floats(state.last_texture_update.size() / sizeof(float));
    std::memcpy(floats.data(), state.last_texture_update.data(),
                floats.size() * sizeof(float));
    return floats;
}

// A light's texels: from texel 3, five a light.
std::size_t light_at(std::size_t light) {
    return (3 + light * 5) * 4;
}

Light point_at(Vec3 position, float range = 2.0f) {
    return Light{.type = LightType::Point, .position = position, .intensity = 1.0f,
                 .range = range};
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "The forward renderer sends the lights in view, before any pass") {
    start();
    const std::array meshes{mesh(0)};
    // In view, and far behind the camera at z = 5.
    const std::array lights{point_at(Vec3{0.0f, 0.0f, 0.0f}),
                            // Farther from the camera than the point, so it comes second.
                            Light{.type = LightType::Spot, .position = Vec3{1.0f, 0.0f, -2.0f},
                                  .direction = Vec3{0.0f, -1.0f, 0.0f}, .range = 3.0f},
                            point_at(Vec3{0.0f, 0.0f, 50.0f})};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size, .view = view_from({0, 0, 5}),
                                   .lights = lights, .meshes = meshes},
                             &stats);
    CHECK(stats.lights == 2);
    CHECK(stats.lights_dropped == 0);

    const auto update = std::ranges::find_if(
        calls, [](const std::string& call) { return call.starts_with("update_texture"); });
    REQUIRE(update != calls.end());
    CHECK(update < std::ranges::find(calls, "render_targets"));

    // The header: two lights in one cluster, then the lights, each its four texels.
    const std::vector<float> texels = light_texels(state);
    REQUIRE(texels.size() >= 256 * 4);
    CHECK(texels[0] == 2.0f);
    CHECK(texels[1] == 1.0f);
    CHECK(texels[2] == 1.0f);
    CHECK(texels[3] == 1.0f);
    const auto cluster_start = static_cast<std::size_t>(texels[6]);
    CHECK(texels[cluster_start * 4 + 1] == 2.0f);
    // The spot: its range, a type of 1, and its direction.
    const std::size_t spot = light_at(1);
    CHECK(texels[spot + 3] == 3.0f);
    CHECK(texels[spot + 7] == 1.0f);
    CHECK(texels[spot + 9] == Approx(-1.0f));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer takes the 16 nearest lights") {
    start();
    const std::array meshes{mesh(0)};
    std::vector<Light> lights;
    for (int index = 0; index < 20; ++index) {
        lights.push_back(point_at(Vec3{0.0f, 0.0f, -static_cast<float>(index)}, 1.0f));
    }
    FrameStats stats;
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .lights = lights, .meshes = meshes},
         &stats);
    CHECK(stats.lights == 16);
    CHECK(stats.lights_dropped == 4);
    // The nearest first: the one at the origin is 5 from the camera, the farthest kept 20.
    const std::vector<float> texels = light_texels(state);
    CHECK(texels[light_at(0) + 2] == 0.0f);
    CHECK(texels[light_at(15) + 2] == -15.0f);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer's light limit comes from the configuration") {
    start("[renderer]\nmax_lights = 1");
    const std::array meshes{mesh(0)};
    const std::array lights{point_at(Vec3{}), point_at(Vec3{1.0f, 0.0f, 0.0f})};
    FrameStats stats;
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .lights = lights, .meshes = meshes},
         &stats);
    CHECK(stats.lights == 1);
    CHECK_FALSE(make("[renderer]\nmax_lights = 17").value()->start(device).has_value());
}

// Where forward.slang's light_shadow looks `point` up for a light, working its view out from the
// light's texels as the shader does (ADR 0076): its place in a shadow map `map_width` texels
// across, in texels, and its depth there.
std::array<float, 3> shadow_lookup(const std::vector<float>& texels, std::size_t light, Vec3 point,
                                   float map_width) {
    const std::size_t at = light_at(light);
    const Vec3 position{texels[at], texels[at + 1], texels[at + 2]};
    const float range = texels[at + 3];
    const bool spot = texels[at + 7] > 0.5f;
    const std::array<float, 4> square{texels[at + 16], texels[at + 17], texels[at + 18],
                                      texels[at + 19]};
    const Vec3 away = point - position;
    Vec3 forward{texels[at + 8], texels[at + 9], texels[at + 10]};
    float corner_x = square[0];
    float corner_y = square[1];
    if (!spot) {
        const Vec3 extent{std::abs(away.x), std::abs(away.y), std::abs(away.z)};
        int face = 0;
        if (extent.x >= extent.y && extent.x >= extent.z) {
            face = away.x >= 0.0f ? 0 : 1;
            forward = Vec3{away.x >= 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f};
        } else if (extent.y >= extent.z) {
            face = away.y >= 0.0f ? 2 : 3;
            forward = Vec3{0.0f, away.y >= 0.0f ? 1.0f : -1.0f, 0.0f};
        } else {
            face = away.z >= 0.0f ? 4 : 5;
            forward = Vec3{0.0f, 0.0f, away.z >= 0.0f ? 1.0f : -1.0f};
        }
        const int across = std::max(static_cast<int>(map_width / square[2] + 0.5f), 1);
        const int index = static_cast<int>(square[0] + 0.5f) + face;
        corner_x = static_cast<float>(index % across) * square[2];
        corner_y = square[1] + static_cast<float>(index / across) * square[2];
    }
    const float depth = core::dot(forward, away);
    const Vec3 up = std::abs(forward.y) > 0.99f ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 1.0f, 0.0f};
    const Vec3 right = core::normalized(core::cross(forward, up));
    const Vec3 view_up = core::cross(right, forward);
    const float far = std::max(range, 0.2f);
    const float near = std::clamp(far * 0.005f, 0.02f, 0.1f);
    const float x = core::dot(right, away) * square[3] / depth;
    const float y = core::dot(view_up, away) * square[3] / depth;
    return {corner_x + (x * 0.5f + 0.5f) * square[2], corner_y + (0.5f - y * 0.5f) * square[2],
            far * (depth - near) / ((far - near) * depth)};
}

// The same as shadow_lookup, through the matrices core::look_at and core::perspective make, as
// the map is drawn with, so a mistake in the shader's arithmetic shows as a difference.
std::array<float, 3> matrix_lookup(const std::vector<float>& texels, std::size_t light, Vec3 point,
                                   Vec3 forward, std::array<float, 2> corner) {
    const std::size_t at = light_at(light);
    const Vec3 position{texels[at], texels[at + 1], texels[at + 2]};
    const float far = std::max(texels[at + 3], 0.2f);
    const float near = std::clamp(far * 0.005f, 0.02f, 0.1f);
    const float size = texels[at + 18];
    const float field = 2.0f * std::atan(1.0f / texels[at + 19]);
    const Vec3 up = std::abs(forward.y) > 0.99f ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 1.0f, 0.0f};
    const core::Mat4 view_projection = core::perspective(field, 1.0f, near, far) *
                                       core::look_at(position, position + forward, up);
    const core::Vec4 clip = view_projection * core::Vec4{point.x, point.y, point.z, 1.0f};
    return {corner[0] + (clip.x / clip.w * 0.5f + 0.5f) * size,
            corner[1] + (0.5f - clip.y / clip.w * 0.5f) * size, clip.z / clip.w};
}

// Where a light's shadow is in the shadow map: its square's left, top and size, for a point
// light its first square's.
std::array<float, 3> shadow_square(const std::vector<float>& texels, std::size_t light) {
    const std::size_t at = light_at(light) + 16;
    return {texels[at], texels[at + 1], texels[at + 2]};
}

// How many samples a pixel takes of a light's shadow and of the sun's: in the frame's uniforms,
// beside the sun's direction, the lights' count and 16 times the sun's (ADR 0076, 0077).
float shadow_samples(const FakeDeviceState& state) {
    float samples = 0.0f;
    std::memcpy(&samples, state.last_uniforms.data() + 64 + 16 + 12, sizeof(samples));
    return samples;
}

Light shadowed_spot(Vec3 position) {
    return Light{.type = LightType::Spot,
                 .position = position,
                 .direction = Vec3{0.0f, -1.0f, 0.0f},
                 .intensity = 5.0f,
                 .range = 10.0f,
                 .casts_shadows = true};
}

TEST_CASE_FIXTURE(Fixture, "Shaders filter shadows where the device can't (ADR 0081)") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    const auto described = [&] {
        start("[renderer.shadows]\nmode = \"on\"");
        return std::string(renderer->describe());
    };

    // Most devices filter comparisons themselves.
    CHECK_FALSE(contains(described(), "filtered by the shaders"));
    // Elsewhere the device has the shaders do it, and the renderer says so.
    state.filters_depth_compares = false;
    CHECK(contains(described(), "all filtered by the shaders"));
}

TEST_CASE_FIXTURE(Fixture, "Spot lights cast shadows into squares below the cascades") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 4\nresolution = 2048\npoint_lights = 0");
    const std::array meshes{mesh(0), mesh(3)};
    // Two spots that cast shadows over the parts, and one that doesn't.
    const std::array lights{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f}),
                            shadowed_spot(Vec3{0.5f, 3.0f, 0.0f}),
                            Light{.type = LightType::Spot, .position = Vec3{0.0f, 3.0f, 1.0f},
                                  .direction = Vec3{0.0f, -1.0f, 0.0f}}};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .view = view_from({0, 3, 8}),
                                   .sun = Sunlight{},
                                   .lights = lights,
                                   .meshes = meshes},
                             &stats);

    CHECK(stats.spot_shadows == 2);
    CHECK(stats.spot_shadows_dropped == 0);
    // Both casters into each cascade, then into each spot's square.
    CHECK(stats.shadow_casters == 2 * 4 + 2 * 2);
    CHECK(std::ranges::count(calls, "scissor 0 4096 1024 1024") == 1);
    CHECK(std::ranges::count(calls, "scissor 1024 4096 1024 1024") == 1);
    CHECK(std::ranges::count(calls, "scissor 2048 4096 1024 1024") == 0);

    // The shadowed spots say so; the other doesn't. Each says where its square is, the nearest
    // the first.
    const std::vector<float> texels = light_texels(state);
    std::vector<std::size_t> shadowed;
    for (std::size_t light = 0; light < 3; ++light) {
        if (texels[light_at(light) + 13] > 0.5f) {
            shadowed.push_back(light);
        }
    }
    REQUIRE(shadowed.size() == 2);
    CHECK(shadow_square(texels, shadowed[0]) == std::array{0.0f, 4096.0f, 1024.0f});
    CHECK(shadow_square(texels, shadowed[1]) == std::array{1024.0f, 4096.0f, 1024.0f});
    // How many samples a pixel takes of them and of the sun's shadow: on PCs, nine (ADR 0062,
    // 0077).
#if !defined(__ANDROID__)
    CHECK(shadow_samples(state) == 9.0f + 16.0f * 9.0f);
#endif
    // The view the shader works out from the first's texels takes the point under it into the
    // middle of its square, as the matrix the map is drawn with does: in a map of 4096 by
    // 4096 + 1024 texels.
    const std::array<float, 3> below =
        shadow_lookup(texels, shadowed[0], Vec3{0.0f, 0.0f, 0.0f}, 4096.0f);
    CHECK(below[0] == Approx(512.0f).epsilon(0.001));
    CHECK(below[1] == Approx(4096.0f + 512.0f).epsilon(0.001));
    CHECK(below[2] > 0.0f);
    CHECK(below[2] < 1.0f);
    // Off to one side and nearer, as the matrices have it.
    const Vec3 aside{0.6f, 1.0f, -0.3f};
    const std::array<float, 3> looked = shadow_lookup(texels, shadowed[0], aside, 4096.0f);
    const std::array<float, 3> drawn = matrix_lookup(texels, shadowed[0], aside,
                                                     Vec3{0.0f, -1.0f, 0.0f}, {0.0f, 4096.0f});
    CHECK(looked[0] == Approx(drawn[0]).epsilon(1e-4));
    CHECK(looked[1] == Approx(drawn[1]).epsilon(1e-4));
    CHECK(looked[2] == Approx(drawn[2]).epsilon(1e-5));
}

TEST_CASE_FIXTURE(Fixture, "Spot lights cast shadows without the sun's, up to the limit") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024\nspot_lights = 1");
    const std::array meshes{mesh(0)};
    const std::array lights{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f}),
                            shadowed_spot(Vec3{0.0f, 3.0f, -3.0f})};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .view = view_from({0, 3, 8}),
                                   .sun = Sunlight{.casts_shadows = false},
                                   .lights = lights,
                                   .meshes = meshes},
                             &stats);

    // The nearest spot's square only, below the one cascade, which nothing is drawn into.
    CHECK(stats.spot_shadows == 1);
    CHECK(stats.spot_shadows_dropped == 1);
    CHECK(stats.shadow_casters == 1);
    CHECK(std::ranges::count(calls, "scissor 0 1024 1024 1024") == 1);
    CHECK(std::ranges::count(calls, "scissor 0 0 1024 1024") == 0);
    // The scene reads the map.
    CHECK(std::ranges::any_of(calls, [](const std::string& c) { return c.ends_with(" at 2"); }));

    // Without shadows, spot lights cast none either.
    Fixture off;
    off.state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    off.start("[renderer.shadows]\nmode = \"off\"");
    FrameStats off_stats;
    const Calls off_calls = off.draw(Frame{.size = k_size,
                                           .view = view_from({0, 3, 8}),
                                           .lights = lights,
                                           .meshes = meshes},
                                     &off_stats);
    CHECK(off_stats.spot_shadows == 0);
    CHECK(std::ranges::find(off_calls, "render_targets") == off_calls.end());
}

TEST_CASE_FIXTURE(Fixture, "Point lights cast shadows into six squares, one along each axis") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024\nspot_lights = 0\n"
          "point_lights = 1\npoint_resolution = 256");
    // A part half a meter across, below the light.
    std::array meshes{mesh(0)};
    meshes[0].bounds.add(Vec3{-0.25f, -0.25f, -0.25f});
    meshes[0].bounds.add(Vec3{0.25f, 0.25f, 0.25f});
    Light lamp = point_at(Vec3{0.0f, 2.0f, 0.0f}, 6.0f);
    lamp.casts_shadows = true;
    Light other = point_at(Vec3{0.0f, 2.0f, -3.0f}, 6.0f);
    other.casts_shadows = true;
    const std::array lights{lamp, other};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .view = view_from({0, 3, 8}),
                                   .sun = Sunlight{.casts_shadows = false},
                                   .lights = lights,
                                   .meshes = meshes},
                             &stats);

    // One point light's shadow, the nearest's; the other is left out.
    CHECK(stats.point_shadows == 1);
    CHECK(stats.point_shadows_dropped == 1);
    // Four squares of 256 to a row below the cascade: four, then two in the next row.
    CHECK(std::ranges::count(calls, "scissor 0 1024 256 256") == 1);
    CHECK(std::ranges::count(calls, "scissor 768 1024 256 256") == 1);
    CHECK(std::ranges::count(calls, "scissor 256 1280 256 256") == 1);
    CHECK(std::ranges::count(calls, "scissor 512 1280 256 256") == 0);
    // The part below the light is seen only by the view looking down, -Y, the fourth.
    CHECK(stats.shadow_casters == 1);

    const std::vector<float> texels = light_texels(state);
    // The lamp, the nearer, has the shadow: its squares are the point lights' first, in rows
    // from 1024 down.
    CHECK(texels[light_at(0) + 13] == 1.0f);
    CHECK(texels[light_at(1) + 13] == 0.0f);
    CHECK(shadow_square(texels, 0) == std::array{0.0f, 1024.0f, 256.0f});
    // The point below the light is looked up in the view looking down, the fourth, in the
    // middle of its square, the last quarter across the map's first row of them.
    const std::array<float, 3> below =
        shadow_lookup(texels, 0, Vec3{0.0f, 0.0f, 0.0f}, 1024.0f);
    CHECK(below[0] == Approx(768.0f + 128.0f).epsilon(0.001));
    CHECK(below[1] == Approx(1024.0f + 128.0f).epsilon(0.001));
    CHECK(below[2] > 0.0f);
    CHECK(below[2] < 1.0f);
    // Off to the sides, in the views along -Y and +X, as the matrices have them.
    for (const auto& [point, forward, corner] :
         {std::tuple{Vec3{0.4f, 0.5f, -0.7f}, Vec3{0.0f, -1.0f, 0.0f}, std::array{768.0f, 1024.0f}},
          std::tuple{Vec3{2.0f, 2.5f, 0.4f}, Vec3{1.0f, 0.0f, 0.0f}, std::array{0.0f, 1024.0f}}}) {
        const std::array<float, 3> looked = shadow_lookup(texels, 0, point, 1024.0f);
        const std::array<float, 3> drawn = matrix_lookup(texels, 0, point, forward, corner);
        CHECK(looked[0] == Approx(drawn[0]).epsilon(1e-4));
        CHECK(looked[1] == Approx(drawn[1]).epsilon(1e-4));
        CHECK(looked[2] == Approx(drawn[2]).epsilon(1e-5));
    }
    const auto map = std::ranges::find_if(state.textures, [](const auto& desc) {
        return desc.render_target && desc.format == rhi::TextureFormat::Depth32Float &&
               desc.width == 1024 && desc.height == 1024 + 512;
    });
    CHECK(map != state.textures.end());
}

TEST_CASE_FIXTURE(Fixture, "Shadows of lights are kept while nothing they see changes") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024\n"
          "point_resolution = 256");
    // A part below the lights.
    std::array meshes{mesh(0)};
    meshes[0].bounds.add(Vec3{-0.25f, -0.25f, -0.25f});
    meshes[0].bounds.add(Vec3{0.25f, 0.25f, 0.25f});
    Light lamp = point_at(Vec3{0.0f, 2.0f, 0.0f}, 6.0f);
    lamp.casts_shadows = true;
    std::array lights{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f}), lamp};
    const auto frame = [&] {
        return Frame{.size = k_size,
                     .view = view_from({0, 3, 8}),
                     .sun = Sunlight{},
                     .lights = lights,
                     .meshes = meshes};
    };

    // The first frame clears the whole map and draws all seven views of the two lights.
    FrameStats stats;
    draw(frame(), &stats);
    CHECK(stats.shadow_views_kept == 0);
    REQUIRE_FALSE(state.depth_clears.empty());
    CHECK(state.depth_clears.front() == 1.0f);

    // The same again: the map keeps what it has, the cascade alone is cleared and drawn, and the
    // lights' views are kept. Phones draw the whole map again in a frame with the sun's cascades.
    state.depth_clears.clear();
    Calls calls = draw(frame(), &stats);
#if defined(__ANDROID__)
    CHECK(stats.shadow_views_kept == 0);
    CHECK(std::ranges::count(calls, "scissor 0 1024 1024 1024") == 1);
    REQUIRE_FALSE(state.depth_clears.empty());
    CHECK(state.depth_clears.front() == 1.0f);
#else
    CHECK(stats.shadow_views_kept == 7);
    REQUIRE_FALSE(state.depth_clears.empty());
    CHECK_FALSE(state.depth_clears.front().has_value());
    CHECK(stats.shadow_casters == 1);
    CHECK(std::ranges::count(calls, "scissor 0 0 1024 1024") == 1);
    CHECK(std::ranges::count(calls, "scissor 0 1024 1024 1024") == 0);
    // The cascade's square is cleared to the far plane first, with a pipeline that always writes.
    CHECK(std::ranges::count(calls, "vertices 3") >= 1);
    CHECK(std::ranges::any_of(state.pipelines, [](const rhi::PipelineDesc& desc) {
        return desc.depth_compare == rhi::DepthCompare::Always && desc.depth_write &&
               !desc.color_target.has_value();
    }));

    // Moving the part redraws every view that sees it: the spot's, and the point light's view
    // down.
    meshes[0].model = core::translation(Vec3{0.0f, 0.1f, 0.0f});
    calls = draw(frame(), &stats);
    CHECK(stats.shadow_views_kept == 7 - 2);
    CHECK(std::ranges::count(calls, "scissor 0 1024 1024 1024") == 1);

    // Moving the spot redraws its view only.
    draw(frame(), &stats);
    CHECK(stats.shadow_views_kept == 7);
    lights[0].position.x = 0.2f;
    draw(frame(), &stats);
    CHECK(stats.shadow_views_kept == 6);
#endif
}

TEST_CASE_FIXTURE(Fixture, "Without the sun's shadows, a frame with nothing to draw skips the pass") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024");
    const std::array meshes{mesh(0)};
    const std::array lights{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f})};
    const Frame frame{.size = k_size,
                      .view = view_from({0, 3, 8}),
                      .sun = Sunlight{.casts_shadows = false},
                      .lights = lights,
                      .meshes = meshes};
    draw(frame);
    FrameStats stats;
    const Calls calls = draw(frame, &stats);
    CHECK(stats.shadow_views_kept == 1);
    CHECK(std::ranges::find(calls, "render_targets") == calls.end());
    // The scene still reads the map.
    CHECK(std::ranges::any_of(calls, [](const std::string& c) { return c.ends_with(" at 2"); }));
}

namespace {

// The pipeline bound before the last draw of a frame's calls: the lit pass's, after the shadows'.
std::string last_pipeline(const Calls& calls) {
    const auto draw = std::find_if(calls.rbegin(), calls.rend(), [](const std::string& c) {
        return c.starts_with("draw 0+3");
    });
    REQUIRE(draw != calls.rend());
    const auto bound = std::find_if(draw, calls.rend(), [](const std::string& c) {
        return c.starts_with("pipeline");
    });
    REQUIRE(bound != calls.rend());
    return *bound;
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "Lit parts read lights' shadows only in frames with one in view") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024");
    const std::array meshes{mesh(0)};
    const std::array shadowed{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f})};
    const std::array plain{point_at(Vec3{0.0f, 2.0f, 0.0f})};
    const auto frame = [&](std::span<const Light> lights) {
        return Frame{.size = k_size,
                     .view = view_from({0, 3, 8}),
                     .sun = Sunlight{},
                     .lights = lights,
                     .meshes = meshes};
    };

    // Without a light's shadow in view, the lighter shaders; with one, those that read it; and
    // the lighter ones again after (ADR 0063).
    const std::string without = last_pipeline(draw(frame(plain)));
    const std::string with = last_pipeline(draw(frame(shadowed)));
    CHECK(without != with);
    CHECK(last_pipeline(draw(frame(plain))) == without);

    // Where no light may cast a shadow, the shaders that read them aren't made: 12 pipelines
    // fewer, each lit kind one- and double-sided.
    const std::size_t made = state.pipelines.size();
    Fixture none;
    none.state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    none.start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024\n"
               "spot_lights = 0\npoint_lights = 0");
    CHECK(none.state.pipelines.size() + 12 == made);
}

TEST_CASE_FIXTURE(Fixture,
                  "Lit parts are drawn with fog's shaders only in frames with fog (ADR 0146)") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024");
    const std::array meshes{mesh(0)};
    const std::array shadowed{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f})};
    Frame frame{.size = k_size, .view = view_from({0, 3, 8}), .sun = Sunlight{}, .meshes = meshes};

    // A game without fog makes none of its pipelines, and neither does a fog that hides nothing.
    const std::size_t made = state.pipelines.size();
    const std::string without = last_pipeline(draw(frame));
    frame.fog = Fog{.density = 0.0f};
    CHECK(last_pipeline(draw(frame)) == without);
    frame.fog = Fog{.most = 0.0f};
    CHECK(last_pipeline(draw(frame)) == without);
    CHECK(state.pipelines.size() == made);

    // The first frame with one makes those its parts need, out of view too, and no others.
    std::array more{mesh(0), mesh(3)};
    more[1].material.double_sided = true;
    more[1].bounds = {.min = {500, 0, 0}, .max = {501, 1, 1}};
    frame.meshes = more;
    frame.fog = Fog{};
    const std::string with = last_pipeline(draw(frame));
    CHECK(with != without);
    const std::size_t with_fog = state.pipelines.size();
    CHECK(with_fog == made + 2);
    // Those that read lights' shadows come with a light that casts them.
    frame.lights = shadowed;
    const std::string with_shadows = last_pipeline(draw(frame));
    CHECK(with_shadows != with);
    frame.fog.reset();
    CHECK(last_pipeline(draw(frame)) != with_shadows);
    frame.lights = {};
    CHECK(last_pipeline(draw(frame)) == without);
    CHECK(state.pipelines.size() == with_fog + 2);

    // Fog over the sky, particles and trails has pipelines of its own too.
    const std::array dots{ParticleQuad{.position = {0, 0, 0}, .size = 1.0f}};
    const std::array particles{ParticleBatch{.particles = dots}};
    frame.particles = particles;
    frame.environment = Environment{.radiance = {.index = 9, .generation = 1}, .levels = 6};
    draw(frame);
    CHECK(state.pipelines.size() == with_fog + 2);
    frame.fog = Fog{};
    draw(frame);
    CHECK(state.pipelines.size() == with_fog + 4);

    files.missing = {"assets:/shaders/forward_fog.frag.fake"};
    CHECK_FALSE(renderer->load_shaders(files.reader()).has_value());
}

TEST_CASE_FIXTURE(Fixture, "Shadows of lights can be drawn every frame instead") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024\n"
          "keep_unchanged = false");
    const std::array meshes{mesh(0)};
    const std::array lights{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f})};
    const Frame frame{.size = k_size,
                      .view = view_from({0, 3, 8}),
                      .sun = Sunlight{.casts_shadows = false},
                      .lights = lights,
                      .meshes = meshes};
    draw(frame);
    state.depth_clears.clear();
    FrameStats stats;
    draw(frame, &stats);
    CHECK(stats.shadow_views_kept == 0);
    REQUIRE(state.depth_clears.size() == 1);
    CHECK(state.depth_clears.front() == 1.0f);
    CHECK_FALSE(make("[renderer.shadows]\nkeep_unchanged = 1").value()->start(device).has_value());
}

// The instances a particle draw sent, as particles.slang reads them: middle and size, color, the
// rotation's cosine and sine with 1 in z if additive, and the part of the texture shown.
std::vector<std::array<float, 16>> particle_instances(const FakeDeviceState& state) {
    std::vector<std::array<float, 16>> instances(state.last_instances.size() /
                                                 sizeof(std::array<float, 16>));
    std::memcpy(instances.data(), state.last_instances.data(),
                instances.size() * sizeof(std::array<float, 16>));
    return instances;
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws particles after the scene, farthest first") {
    start();
    const std::array smoke{
        ParticleQuad{.position = {0.0f, 0.0f, 2.0f}, .size = 0.5f},
        ParticleQuad{.position = {0.0f, 0.0f, -3.0f}, .size = 0.7f,
                     .color = {1.0f, 0.5f, 0.25f, 0.5f}},
        ParticleQuad{.position = {0.0f, 0.0f, 0.0f}, .size = 0.6f},
    };
    const std::array sparks{
        ParticleQuad{.position = {1.0f, 0.0f, 0.0f},
                     .size = 0.1f,
                     .rotation = 1.5707963f,
                     .uv = {0.25f, 0.5f, 0.5f, 1.0f}},
    };
    const std::array batches{
        ParticleBatch{.particles = sparks, .blend = ParticleBlend::Additive},
        ParticleBatch{.particles = smoke,
                      .texture = rhi::TextureHandle{.index = 7, .generation = 1}},
    };
    const std::array meshes{part_with(0, AlphaMode::Blend, Vec3{0.0f, 0.0f, 0.0f})};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .view = view_from({0, 0, 5}),
                                   .meshes = meshes,
                                   .particles = batches},
                             &stats);
    CHECK(stats.particles == 4);
    CHECK(stats.particles_dropped == 0);

    // The blended part, then the smoke with its texture, then the sparks without one.
    std::vector<std::string> order;
    for (const std::string& call : calls) {
        if (call.starts_with("draw ") || (call.starts_with("bind_texture") &&
                                         call.find(" at ") == std::string::npos)) {
            order.push_back(call);
        }
    }
    const auto smoke_draw = std::ranges::find(order, "draw 0+6 x3");
    const auto sparks_draw = std::ranges::find(order, "draw 0+6 x1");
    REQUIRE(smoke_draw != order.end());
    REQUIRE(sparks_draw != order.end());
    CHECK(std::ranges::find(order, "draw 0+3 x1") < smoke_draw);
    CHECK(*(smoke_draw - 1) == "bind_texture 7");
    CHECK(*(sparks_draw - 1) == "bind_texture 0");
    CHECK(smoke_draw < sparks_draw);

    // The last draw's instances: the spark, turned a quarter. Whether it adds its light is the
    // batch's, in the draw's constants.
    const auto spark = particle_instances(state);
    REQUIRE(spark.size() == 1);
    CHECK(spark[0][0] == Approx(1.0f));
    CHECK(spark[0][3] == Approx(0.1f));
    CHECK(spark[0][8] == Approx(0.0f).epsilon(0.001));
    CHECK(spark[0][9] == Approx(1.0f));
    CHECK(spark[0][10] == Approx(0.0f));
    // The part of its texture it shows, such as a flipbook's frame.
    CHECK(spark[0][12] == Approx(0.25f));
    CHECK(spark[0][13] == Approx(0.5f));
    CHECK(spark[0][14] == Approx(0.5f));
    CHECK(spark[0][15] == Approx(1.0f));

    // The particle pipeline blends premultiplied, tests depth without writing it, and draws both
    // faces.
    // Particles and sprites both send 64 bytes a square; particles are the ones tested for depth.
    const auto particles = std::ranges::find_if(state.pipelines, [](const rhi::PipelineDesc& desc) {
        return desc.instance_stride == 64 && desc.depth_test;
    });
    REQUIRE(particles != state.pipelines.end());
    CHECK(particles->blend == rhi::BlendMode::PremultipliedAlpha);
    CHECK(particles->depth_test);
    CHECK_FALSE(particles->depth_write);
    CHECK(particles->cull == rhi::CullMode::None);
}

TEST_CASE_FIXTURE(Fixture, "Particles moved on the GPU are drawn from their buffer as instances") {
    start();
    // 30 slots from slot 50 of 64: 14 to the end, then 16 from the first, each instance 64 bytes.
    const std::array batches{ParticleBatch{
        .gpu_instances = rhi::BufferHandle{.index = 5, .generation = 1},
        .gpu_count = 30,
        .gpu_first = 50,
        .gpu_slots = 64,
    }};
    FrameStats stats;
    const Calls calls =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .particles = batches}, &stats);
    CHECK(stats.particles == 30);
    const auto first = std::ranges::find(calls, "instance buffer 5 from 3200");
    REQUIRE(first != calls.end());
    CHECK(*(first + 1) == "draw 0+6 x14");
    REQUIRE(first + 3 <= calls.end());
    CHECK(*(first + 2) == "instance buffer 5 from 0");
    CHECK(*(first + 3) == "draw 0+6 x16");
    // Read as instances, with the same pipeline as particles moved on the CPU: none reads them as
    // storage.
    CHECK(std::ranges::none_of(calls, [](const std::string& call) {
        return call.starts_with("storage 5");
    }));

    // A run that doesn't wrap is one draw.
    const std::array whole{ParticleBatch{
        .gpu_instances = rhi::BufferHandle{.index = 5, .generation = 1},
        .gpu_count = 10,
        .gpu_first = 4,
        .gpu_slots = 64,
    }};
    const Calls once =
        draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .particles = whole});
    CHECK(std::ranges::count_if(once, [](const std::string& call) {
              return call.starts_with("instance buffer");
          }) == 1);
    CHECK(std::ranges::find(once, "instance buffer 5 from 256") != once.end());
    CHECK(std::ranges::find(once, "draw 0+6 x10") != once.end());
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws trails as ribbons facing the camera") {
    // Without HDR, so the trails are the frame's last vertices, with no tone mapping after them.
    start("[renderer]\nhdr = \"off\"");
    // A trail of three points along X, in front of the camera, and one too short to draw.
    const std::array points{
        TrailPoint{.position = {-1.0f, 0.0f, 0.0f}, .width = 0.2f},
        TrailPoint{.position = {0.0f, 0.0f, 0.0f}, .width = 0.4f},
        TrailPoint{.position = {1.0f, 0.0f, 0.0f}, .width = 0.4f},
        TrailPoint{.position = {5.0f, 0.0f, 0.0f}},
    };
    const std::array<std::uint32_t, 2> lengths{3, 1};
    const std::array batches{TrailBatch{.points = points, .lengths = lengths}};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .trails = batches},
                             &stats);
    CHECK(stats.trails == 1);
    CHECK(stats.trail_segments == 2);
    // Two triangles a segment, sent as they are.
    CHECK(std::ranges::find(calls, "vertices 12") != calls.end());
    std::vector<std::array<float, 9>> vertices(state.last_vertices.size() / 36);
    std::memcpy(vertices.data(), state.last_vertices.data(), vertices.size() * 36);
    REQUIRE(vertices.size() == 12);
    // Seen from +Z, the ribbon goes along X and spreads along Y: half the width each way.
    CHECK(std::abs(vertices[0][1]) == Approx(0.1f));
    CHECK(vertices[0][2] == Approx(0.0f));
    CHECK(std::abs(vertices[2][1]) == Approx(0.2f));
    // Along the trail from 0 to 1, and across it from 0 to 1.
    CHECK(vertices[0][3] == Approx(0.0f));
    CHECK(vertices[0][4] == Approx(0.0f));
    CHECK(vertices[1][4] == Approx(1.0f));
    CHECK(vertices[2][3] == Approx(0.5f));

    const auto trails = std::ranges::find_if(state.pipelines, [](const rhi::PipelineDesc& desc) {
        return desc.vertex_stride == 36;
    });
    REQUIRE(trails != state.pipelines.end());
    CHECK(trails->blend == rhi::BlendMode::PremultipliedAlpha);
    CHECK(trails->depth_test);
    CHECK_FALSE(trails->depth_write);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer sorts blended particles farthest first") {
    start();
    const std::array smoke{
        ParticleQuad{.position = {0.0f, 0.0f, 2.0f}, .size = 0.5f},
        ParticleQuad{.position = {0.0f, 0.0f, -3.0f}, .size = 0.7f},
        ParticleQuad{.position = {0.0f, 0.0f, 0.0f}, .size = 0.6f},
    };
    const std::array batches{ParticleBatch{.particles = smoke}};
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .particles = batches});
    const auto instances = particle_instances(state);
    REQUIRE(instances.size() == 3);
    CHECK(instances[0][3] == Approx(0.7f));
    CHECK(instances[1][3] == Approx(0.6f));
    CHECK(instances[2][3] == Approx(0.5f));
    CHECK(instances[0][10] == Approx(0.0f));
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws no particles without a view") {
    start();
    const std::array smoke{ParticleQuad{.size = 1.0f}};
    const std::array batches{ParticleBatch{.particles = smoke}};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size, .particles = batches}, &stats);
    CHECK(stats.particles == 0);
    CHECK(std::ranges::find(calls, "draw 0+6 x1") == calls.end());
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer draws sprite batches in order, without a 3D view") {
    start();
    const std::array back{SpriteQuad{.position = {1.0f, 2.0f}, .size = {3.0f, 4.0f}}};
    const std::array front{
        SpriteQuad{.rotation = 1.5707963f, .uv = {0.5f, 0.0f, 0.0f, 1.0f}},
        SpriteQuad{},
    };
    const std::array batches{
        SpriteBatch{.sprites = back,
                    .texture = rhi::TextureHandle{.index = 5, .generation = 1},
                    .texture_width = 32,
                    .texture_height = 16},
        SpriteBatch{.sprites = front, .filter = SpriteFilter::Smooth},
    };
    const std::array<LineVertex, 2> lines{};
    FrameStats stats;
    const Calls calls = draw(Frame{.size = k_size,
                                   .sprite_view = core::orthographic(-5, 5, -5, 5, -1, 1),
                                   .sprites = batches,
                                   .lines = lines},
                             &stats);
    CHECK(stats.sprites == 3);
    // A 2D game's debug lines use the 2D camera.
    CHECK(stats.lines == 1);
    const Calls drawn = only_drawing(calls);
    const auto first_draw = std::ranges::find(drawn, "draw 0+6 x1");
    const auto second_draw = std::ranges::find(drawn, "draw 0+6 x2");
    REQUIRE(first_draw != drawn.end());
    REQUIRE(second_draw != drawn.end());
    CHECK(first_draw < second_draw);
    CHECK(*(first_draw - 1) == "bind_texture 5");
    CHECK(*(second_draw - 1) == "bind_texture 0");

    // The last batch's instances: position and size, texture rectangle, color, pivot and turn.
    std::vector<std::array<float, 16>> instances(state.last_instances.size() / 64);
    std::memcpy(instances.data(), state.last_instances.data(), instances.size() * 64);
    REQUIRE(instances.size() == 2);
    CHECK(instances[0][4] == Approx(0.5f));
    CHECK(instances[0][6] == Approx(0.0f));
    CHECK(instances[0][12] == Approx(0.5f));
    CHECK(instances[0][14] == Approx(0.0f).epsilon(0.001));
    CHECK(instances[0][15] == Approx(1.0f));

    const auto sprites = std::ranges::find_if(state.pipelines, [](const rhi::PipelineDesc& desc) {
        return desc.instance_stride == 64 && !desc.depth_test;
    });
    REQUIRE(sprites != state.pipelines.end());
    CHECK(sprites->blend == rhi::BlendMode::Alpha);
    CHECK_FALSE(sprites->depth_test);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer adds bloom between the HDR scene and tone mapping") {
    state.render_target_formats = {rhi::TextureFormat::Rg11B10Float,
                                   rhi::TextureFormat::Depth32Float};
    SUBCASE("on, by default") {
        start("[renderer.shadows]\nmode = \"off\"");
        const std::array meshes{mesh(0)};
        const Calls calls =
            draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
        // The scene's pass, five images from a quarter of it, 200 x 150, halving down to 12 x 9,
        // and four additions back, the last one in tone mapping, which reads the largest at slot 3.
        const auto passes = std::ranges::count(calls, std::string("render_targets"));
        CHECK(passes == 1 + 5 + 4);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> sizes;
        for (const rhi::TextureDesc& desc : state.textures) {
            if (desc.render_target && desc.width < k_size.width) {
                sizes.emplace_back(desc.width, desc.height);
            }
        }
        CHECK(sizes.front() == std::pair<std::uint32_t, std::uint32_t>{200, 150});
        CHECK(sizes.back() == std::pair<std::uint32_t, std::uint32_t>{12, 9});
        // Then the tone mapping, which draws one triangle into the window.
        const auto last_pass =
            std::find(calls.rbegin(), calls.rend(), std::string("render_targets"));
        CHECK(std::find(calls.rbegin(), last_pass, std::string("vertices 3")) != last_pass);
    }
    SUBCASE("off") {
        start("[renderer]\nbloom = false\n[renderer.shadows]\nmode = \"off\"");
        const std::array meshes{mesh(0)};
        const Calls calls =
            draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
        CHECK(std::ranges::count(calls, std::string("render_targets")) == 1);
    }
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer checks its bloom settings") {
    CHECK_FALSE(make("[renderer]\nbloom = \"yes\"").value()->start(device).has_value());
    CHECK_FALSE(make("[renderer]\nbloom_intensity = -1.0").value()->start(device).has_value());
    CHECK_FALSE(make("[renderer]\nbloom_threshold = 500.0").value()->start(device).has_value());
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer lights the scene from its environment") {
    start();
    const std::array meshes{mesh(0)};
    const rhi::TextureHandle sky{.index = 9, .generation = 1};
    SUBCASE("with the environment behind the scene") {
        const Calls calls = draw(Frame{.size = k_size,
                                       .view = view_from({0, 0, 5}),
                                       .environment = Environment{.radiance = sky,
                                                                  .levels = 6,
                                                                  .intensity = 0.5f,
                                                                  .rotation = 0.0f},
                                       .meshes = meshes});
        // The model, then the sky's triangle behind it, with the environment at slot 7.
        const auto sky_draw = first(calls, "vertices 3");
        const auto model = first(calls, "draw 0+3");
        REQUIRE(sky_draw < static_cast<std::ptrdiff_t>(calls.size()));
        CHECK(model < sky_draw);
        CHECK(std::ranges::find(calls, "bind_texture 9 at 7") != calls.end());
        // The uniforms' last four floats: intensity, the last level, and the rotation.
        std::array<float, 4> environment{};
        REQUIRE(state.last_uniforms.size() == 512);
        std::memcpy(environment.data(), state.last_uniforms.data() + 496, 16);
        CHECK(environment[0] == Approx(0.5f));
        CHECK(environment[1] == Approx(5.0f));
        CHECK(environment[2] == Approx(1.0f));
    }
    SUBCASE("without its background") {
        const Calls calls = draw(Frame{.size = k_size,
                                       .view = view_from({0, 0, 5}),
                                       .environment = Environment{.radiance = sky,
                                                                  .levels = 6,
                                                                  .background = false},
                                       .meshes = meshes});
        CHECK(first(calls, "vertices 3") == static_cast<std::ptrdiff_t>(calls.size()));
        CHECK(std::ranges::find(calls, "bind_texture 9 at 7") != calls.end());
    }
    SUBCASE("without an environment") {
        const Calls calls =
            draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
        CHECK(std::ranges::find(calls, "bind_texture 9 at 7") == calls.end());
        std::array<float, 4> environment{};
        std::memcpy(environment.data(), state.last_uniforms.data() + 496, 16);
        CHECK(environment[0] == Approx(0.0f));
    }
}

TEST_CASE_FIXTURE(Fixture,
                  "The forward renderer sends the fog where only shadow passes read (ADR 0146)") {
    start();
    const std::array meshes{mesh(0)};
    // Color and most; density here, start, falloff; the sun's color; the sky's distance and share.
    const auto fog_sent = [&] {
        std::array<float, 16> fog{};
        REQUIRE(state.last_uniforms.size() == 512);
        std::memcpy(fog.data(), state.last_uniforms.data() + 112, sizeof(fog));
        return fog;
    };
    Frame frame{.size = k_size,
                .clear_color = rhi::ClearColor{1.0f, 1.0f, 1.0f, 1.0f},
                .view = view_from({0.0f, 5.0f, 5.0f}),
                .sun = Sunlight{},
                .meshes = meshes};
    SUBCASE("none in a frame without one") {
        draw(frame);
        for (const float value : fog_sent()) {
            CHECK(value == 0.0f);
        }
        REQUIRE_FALSE(state.color_clears.empty());
        CHECK(state.color_clears.front().r == Approx(1.0f));
    }
    SUBCASE("with its density at the camera's height") {
        frame.fog = Fog{.color = {0.1f, 0.2f, 0.3f},
                        .density = 0.5f,
                        .start = 8.0f,
                        .height = 1.0f,
                        .falloff = 0.25f,
                        .most = 0.75f,
                        .sky = 0.4f,
                        .sun_color = {0.6f, 0.5f, 0.4f}};
        draw(frame);
        const auto fog = fog_sent();
        CHECK(fog[0] == Approx(0.1f));
        CHECK(fog[3] == Approx(0.75f));
        // The camera is 4 m above its height.
        CHECK(fog[4] == Approx(0.5f * std::exp(-1.0f)));
        CHECK(fog[5] == Approx(8.0f));
        CHECK(fog[6] == Approx(0.25f));
        CHECK(fog[8] == Approx(0.6f));
        CHECK(fog[12] == Approx(100.0f));
        CHECK(fog[13] == Approx(0.4f));
        // Without a sky, the color behind the scene is what the fog leaves at the far distance.
        const float amount = 0.75f * (1.0f - std::exp(-92.0f * 0.5f * std::exp(-1.0f)));
        REQUIRE_FALSE(state.color_clears.empty());
        CHECK(state.color_clears.front().r == Approx(1.0f + (0.1f - 1.0f) * amount));
        CHECK(state.color_clears.front().b == Approx(1.0f + (0.3f - 1.0f) * amount));
    }
    SUBCASE("without the sun's color when there is no sun") {
        frame.sun.reset();
        frame.fog = Fog{.sun_color = {0.6f, 0.5f, 0.4f}};
        draw(frame);
        CHECK(fog_sent()[8] == 0.0f);
    }
    SUBCASE("finite, however far below the fog's height the camera is") {
        frame.fog = Fog{.height = 1.0e6f, .falloff = 5.0f};
        draw(frame);
        for (const float value : fog_sent()) {
            CHECK(std::isfinite(value));
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer blends shadow cascades over the end of each") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    const std::array meshes{mesh(0)};
    const auto blend_sent = [&] {
        draw(Frame{.size = k_size, .view = view_from({0, 3, 8}), .sun = Sunlight{},
                   .meshes = meshes});
        // The camera's forward direction is the uniforms' second to last vector; w is the blend.
        float blend = -1.0f;
        std::memcpy(&blend, state.last_uniforms.data() + 480 + 12, sizeof(float));
        return blend;
    };
    SUBCASE("by default, a tenth of each cascade's range") {
        start("[renderer.shadows]\nmode = \"on\"\ncascades = 3");
        CHECK(blend_sent() == Approx(0.1f));
    }
    SUBCASE("as set") {
        start("[renderer.shadows]\nmode = \"on\"\ncascades = 3\nblend = 0.25");
        CHECK(blend_sent() == Approx(0.25f));
    }
    SUBCASE("not past half") {
        CHECK_FALSE(make("[renderer.shadows]\nblend = 0.8").value()->start(device).has_value());
    }
}

TEST_CASE_FIXTURE(Fixture, "Soft particles are drawn after the scene, reading its depth") {
    const std::array smoke{ParticleQuad{.position = {0.0f, 0.0f, 0.0f}, .size = 1.0f}};
    const std::array batches{ParticleBatch{.particles = smoke}};
    const std::array meshes{part_with(0, AlphaMode::Opaque, Vec3{0.0f, 0.0f, 0.0f})};
    const Frame frame{.size = k_size,
                      .view = view_from({0, 0, 5}),
                      .meshes = meshes,
                      .particles = batches};
    const auto passes = [](const Calls& calls) {
        return std::ranges::count(calls, "render_targets");
    };

    // In HDR, as soft particles need, and without bloom or shadows, whose passes would come
    // between.
    state.render_target_formats = {rhi::TextureFormat::Rg11B10Float,
                                   rhi::TextureFormat::Depth32Float};
    start("[renderer]\nbloom = false\n[renderer.shadows]\nmode = \"off\"");
    const Calls soft = draw(frame);
    // The scene, the particles over it, then tone mapping into the window.
    REQUIRE(passes(soft) == 2);
    const auto particles_pass = std::ranges::find(soft, "render_targets") + 1;
    const auto second_pass = std::find(particles_pass, soft.end(), "render_targets");
    REQUIRE(second_pass != soft.end());
    // The scene's depth, in the depth read slot, before the particle is drawn.
    const auto depth_bound = std::find_if(second_pass, soft.end(), [](const std::string& call) {
        return call.starts_with("bind_texture") && call.ends_with(" at 1");
    });
    const auto particle_draw = std::find(second_pass, soft.end(), "draw 0+6 x1");
    REQUIRE(depth_bound != soft.end());
    REQUIRE(particle_draw != soft.end());
    CHECK(depth_bound < particle_draw);
    // Their pipeline has no depth of its own.
    const auto pipeline = std::ranges::find_if(state.pipelines, [](const rhi::PipelineDesc& desc) {
        return desc.instance_stride == 64 && desc.color_target.has_value() &&
               !desc.depth_target.has_value() && !desc.depth_test;
    });
    CHECK(pipeline != state.pipelines.end());

    // Turned off, they stay in the scene's pass.
    start("[renderer]\nbloom = false\nsoft_particles = 0.0\n[renderer.shadows]\nmode = \"off\"");
    const Calls hard = draw(frame);
    CHECK(passes(hard) == 1);
}

TEST_CASE_FIXTURE(Fixture, "The forward renderer checks its soft particle setting") {
    CHECK_FALSE(make("[renderer]\nsoft_particles = -1.0").value()->start(device).has_value());
    CHECK_FALSE(make("[renderer]\nsoft_particles = \"yes\"").value()->start(device).has_value());
}

namespace {

std::array<std::byte, 20> parameters_of(float strength) {
    std::array<std::byte, 20> bytes{};
    std::memcpy(bytes.data(), &strength, sizeof(strength));
    return bytes;
}

float read_float(std::span<const std::byte> bytes, std::size_t offset) {
    float value = 0.0f;
    REQUIRE(bytes.size() >= offset + sizeof(value));
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

std::string binding(std::size_t pipeline) {
    return std::format("pipeline {}", pipeline);
}

} // namespace

TEST_CASE("The parameters of a material shader are read as the build wrote them (ADR 0143)") {
    const auto info = parse_material_parameters(
        "size = 28\n[parameters.strength]\noffset = 0\ncomponents = 1\ndefault = [0.15]\n"
        "[parameters.color]\noffset = 16\ncomponents = 3\ndefault = [1.0, 0.5, 0.25]\n");
    REQUIRE(info.has_value());
    CHECK(info.value().size == 28);
    REQUIRE(info.value().parameters.size() == 2);
    const auto color = std::ranges::find(info.value().parameters, std::string("color"),
                                         &MaterialShaderParameter::name);
    REQUIRE(color != info.value().parameters.end());
    CHECK(color->offset == 16);
    CHECK(color->components == 3);
    CHECK(color->fallback == Vec4{1.0f, 0.5f, 0.25f, 0.0f});

    CHECK(parse_material_parameters("size = 0\n").value().parameters.empty());
    CHECK_FALSE(parse_material_parameters("").has_value());
    CHECK_FALSE(parse_material_parameters("size = 100000\n").has_value());
    // Past the end, or not where a float can be.
    for (const int offset : {4, 1, -4}) {
        CHECK_FALSE(parse_material_parameters(
                        std::format("size = 4\n[parameters.a]\noffset = {}\ncomponents = 1\n"
                                    "default = [0.0]\n",
                                    offset))
                        .has_value());
    }
    CHECK_FALSE(parse_material_parameters("size = 8\n[parameters.a]\noffset = 0\ncomponents = 2\n"
                                          "default = [0.0]\n")
                    .has_value());
}

TEST_CASE_FIXTURE(Fixture,
                  "A material shader draws its parts with its own pipeline, time and parameters") {
    start();
    CHECK(renderer->draws_material_shaders());
    const auto leaves = renderer->load_material_shader("leaves", files.reader());
    REQUIRE(leaves.has_value());
    CHECK(leaves.value().id == 1);
    CHECK(leaves.value().parameters.size() == 2);

    // Making what it needs ahead leaves nothing to make in the frame.
    const std::size_t standard = state.pipelines.size();
    REQUIRE(renderer->prepare_material_shader(1, MaterialShaderUse{}).has_value());
    CHECK(state.pipelines.size() == standard + 1);

    const auto same = parameters_of(0.5f);
    const auto other = parameters_of(0.9f);
    std::array meshes{mesh(0), mesh(0), mesh(0), mesh(0), mesh(0)};
    for (std::size_t index = 1; index < meshes.size(); ++index) {
        meshes[index].shader = 1;
        meshes[index].shader_parameters = index < 4 ? same : other;
        meshes[index].entity_values = core::Vec2{static_cast<float>(index), 7.0f};
        meshes[index].more_entity_values = core::Vec2{8.0f, 9.0f};
    }
    const Calls calls = draw(Frame{
        .size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes, .material_time = 12.5f});
    CHECK(state.pipelines.size() == standard + 1);

    // The standard part; the three that share parameters, together though their own numbers
    // differ; and the one with others. The clock is 16 bytes and the parameters 20, in whole vec4s.
    CHECK(std::ranges::count(calls, "draw 0+3 x1") == 2);
    CHECK(std::ranges::count(calls, "draw 0+3 x3") == 1);
    CHECK(std::ranges::count(calls, "draw_uniforms 48") == 2);
    CHECK(std::ranges::count(calls, binding(standard)) == 1);
    CHECK(first(calls, "draw 0+3 x1") < first(calls, binding(standard)));
    CHECK(read_float(state.last_draw_uniforms, 0) == 12.5f);

    // Their own numbers are in the w of two columns of the normals and two of the model
    // matrix, which standard parts leave at 0.
    draw(Frame{
        .size = k_size, .view = view_from({0, 0, 5}), .meshes = std::span(meshes).subspan(1, 3)});
    REQUIRE(state.last_instances.size() == 3 * 160);
    std::multiset<float> values;
    for (std::size_t index = 0; index < 3; ++index) {
        values.insert(read_float(state.last_instances, index * 160 + 92));
        CHECK(read_float(state.last_instances, index * 160 + 108) == 7.0f);
        CHECK(read_float(state.last_instances, index * 160 + 28) == 8.0f);
        CHECK(read_float(state.last_instances, index * 160 + 44) == 9.0f);
        CHECK(read_float(state.last_instances, index * 160 + 60) == 1.0f);
    }
    CHECK(values == std::multiset<float>{1.0f, 2.0f, 3.0f});
    draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = std::span(meshes).first(1)});
    CHECK(read_float(state.last_instances, 92) == 0.0f);
    CHECK(read_float(state.last_instances, 28) == 0.0f);

    // A number no shader has is the standard surface.
    meshes[1].shader = 9;
    const Calls unknown = draw(
        Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = std::span(meshes).first(2)});
    CHECK(first(unknown, "draw_uniforms") == static_cast<std::ptrdiff_t>(unknown.size()));
}

TEST_CASE_FIXTURE(Fixture, "Material shaders read the scene's wind beside the time (ADR 0147)") {
    start();
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    const auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].shader = 1;
    meshes[0].shader_parameters = parameters;
    Frame frame{
        .size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes, .material_time = 2.0f};
    const auto clock = [&] {
        draw(frame);
        return Vec4{
            read_float(state.last_draw_uniforms, 0), read_float(state.last_draw_uniforms, 4),
            read_float(state.last_draw_uniforms, 8), read_float(state.last_draw_uniforms, 12)};
    };
    CHECK(clock() == Vec4{2.0f, 0.0f, 0.0f, 0.0f});

    // As long as it is strong, whatever its direction's length and height.
    frame.wind = Wind{.direction = {3.0f, 9.0f, -4.0f}, .strength = 2.0f, .gusts = 0.25f};
    const Vec4 blowing = clock();
    CHECK(blowing.y == doctest::Approx(1.2f));
    CHECK(blowing.z == doctest::Approx(-1.6f));
    CHECK(blowing.w == 0.25f);
    CHECK(read_float(state.last_draw_uniforms, 16) == 0.5f);

    // What a game may set by mistake is no wind, not one of no direction.
    frame.wind = Wind{.direction = {0.0f, 1.0f, 0.0f}};
    CHECK(clock() == Vec4{2.0f, 0.0f, 0.0f, 0.0f});
    frame.wind = Wind{.strength = -1.0f};
    CHECK(clock() == Vec4{2.0f, 0.0f, 0.0f, 0.0f});
}

TEST_CASE_FIXTURE(Fixture, "Only parts a material shader moves or cuts out cast its own shadow") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\ncascades = 1\nresolution = 1024");
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    const auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].shader = 1;
    meshes[0].shader_parameters = parameters;
    const auto blocks = [&] {
        const Calls calls = draw(Frame{
            .size = k_size, .view = view_from({0, 3, 8}), .sun = Sunlight{}, .meshes = meshes});
        return std::ranges::count(calls, "draw_uniforms 48");
    };
    // In the scene alone; then in the shadow map too.
    CHECK(blocks() == 1);
    meshes[0].shader_moves = true;
    CHECK(blocks() == 2);
    meshes[0].shader_moves = false;
    meshes[0].material.alpha_mode = AlphaMode::Mask;
    CHECK(blocks() == 2);

    // Its shadow pipelines draw depth alone, from both sides.
    const rhi::PipelineDesc& made = state.pipelines.back();
    const bool any_shadow = std::ranges::any_of(state.pipelines, [](const rhi::PipelineDesc& desc) {
        return !desc.color_target.has_value() && desc.depth_target.has_value() &&
               desc.vertex_stride == sizeof(MeshVertex) && desc.instance_stride == 160 &&
               desc.cull == rhi::CullMode::None && desc.slope_depth_bias > 0.0f;
    });
    CHECK(any_shadow);
    CHECK(made.vertex_stride == sizeof(MeshVertex));
}

TEST_CASE_FIXTURE(Fixture, "Material shaders have pipelines of their own in fog (ADR 0146)") {
    start("[renderer.shadows]\nmode = \"off\"");
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    REQUIRE(renderer->prepare_material_shader(1, MaterialShaderUse{}).has_value());
    const auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].shader = 1;
    meshes[0].shader_parameters = parameters;
    Frame frame{.size = k_size, .view = view_from({0, 3, 8}), .meshes = meshes};
    const std::string without = last_pipeline(draw(frame));

    // The first frame with fog readies those that were ready without.
    frame.fog = Fog{};
    const std::string with = last_pipeline(draw(frame));
    CHECK(with != without);
    const std::size_t made = state.pipelines.size();

    // From then on, a new use is ready both ways before it is drawn.
    REQUIRE(
        renderer->prepare_material_shader(1, MaterialShaderUse{.double_sided = true}).has_value());
    CHECK(state.pipelines.size() == made + 2);
    meshes[0].material.double_sided = true;
    draw(frame);
    frame.fog.reset();
    draw(frame);
    CHECK(state.pipelines.size() == made + 2);
    meshes[0].material.double_sided = false;
    CHECK(last_pipeline(draw(frame)) == without);
}

TEST_CASE_FIXTURE(Fixture, "A light's shadow isn't kept over a part that a material shader moves") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer.shadows]\nmode = \"on\"\npoint_lights = 0");
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].bounds.add(Vec3{-0.25f, -0.25f, -0.25f});
    meshes[0].bounds.add(Vec3{0.25f, 0.25f, 0.25f});
    meshes[0].shader = 1;
    meshes[0].shader_parameters = parameters;
    std::array lights{shadowed_spot(Vec3{0.0f, 3.0f, 0.0f})};
    // Draws twice, and says how many views the second kept.
    const auto kept = [&] {
        FrameStats stats;
        for (int count = 0; count < 2; ++count) {
            draw(Frame{.size = k_size,
                       .view = view_from({0, 3, 8}),
                       .lights = lights,
                       .meshes = meshes},
                 &stats);
        }
        return stats.shadow_views_kept;
    };
    // Its standard shadow is the same each frame.
    CHECK(kept() == 1);
    meshes[0].shader_moves = true;
    CHECK(kept() == 0);
    // Nor one whose vertices have changed (ADR 0198).
    meshes[0].shader_moves = false;
    CHECK(kept() == 1);
    meshes[0].reshaped = true;
    CHECK(kept() == 0);
    meshes[0].reshaped = false;

    // Cut-out ones are the same while their parameters and own numbers are.
    meshes[0].shader_moves = false;
    meshes[0].material.alpha_mode = AlphaMode::Mask;
    CHECK(kept() == 1);
    FrameStats stats;
    const auto once = [&] {
        draw(
            Frame{.size = k_size, .view = view_from({0, 3, 8}), .lights = lights, .meshes = meshes},
            &stats);
        return stats.shadow_views_kept;
    };
    CHECK(once() == 1);
    for (float* const number : {&meshes[0].entity_values.x, &meshes[0].entity_values.y,
                                &meshes[0].more_entity_values.x, &meshes[0].more_entity_values.y}) {
        *number = 0.3f;
        CHECK(once() == 0);
        CHECK(once() == 1);
    }
    parameters = parameters_of(0.6f);
    CHECK(once() == 0);
}

TEST_CASE_FIXTURE(Fixture, "A material shader that can't be drawn leaves the standard surface") {
    start();
    files.missing.insert("assets:/shaders/materials/torn/forward_masked.frag.fake");
    CHECK_FALSE(renderer->load_material_shader("torn", files.reader()).has_value());
    CHECK_FALSE(renderer->prepare_material_shader(1, MaterialShaderUse{}).has_value());

    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    state.refuse_pipelines = true;
    CHECK_FALSE(renderer->prepare_material_shader(1, MaterialShaderUse{}).has_value());
    const auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].shader = 1;
    meshes[0].shader_parameters = parameters;
    const Calls calls = draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
    CHECK(std::ranges::count(calls, "draw 0+3 x1") == 1);
    CHECK(first(calls, "draw_uniforms") == static_cast<std::ptrdiff_t>(calls.size()));
}

TEST_CASE_FIXTURE(Fixture,
                  "Loading a material shader again keeps its number, and the old one if it fails") {
    start();
    REQUIRE(renderer->load_material_shader("water", files.reader()).has_value());
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).value().id == 2);
    REQUIRE(renderer->prepare_material_shader(2, MaterialShaderUse{}).has_value());
    const auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].shader = 2;
    meshes[0].shader_parameters = parameters;
    const auto pipeline = [&] {
        const Calls calls =
            draw(Frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes});
        // The last one bound before the part is drawn.
        std::string bound;
        for (const std::string& call :
             std::span(calls).first(static_cast<std::size_t>(first(calls, "draw 0+3 x1")))) {
            if (call.starts_with("pipeline ")) {
                bound = call;
            }
        }
        return bound;
    };
    const std::string before = pipeline();

    // What drew before is made again right away.
    files.parameters = "size = 0\n";
    const auto again = renderer->load_material_shader("leaves", files.reader());
    REQUIRE(again.has_value());
    CHECK(again.value().id == 2);
    CHECK(again.value().parameters.empty());
    const std::string after = pipeline();
    CHECK(after == binding(state.pipelines.size() - 1));
    CHECK(after != before);

    state.refuse_pipelines = true;
    CHECK_FALSE(renderer->load_material_shader("leaves", files.reader()).has_value());
    CHECK(pipeline() == after);
}

TEST_CASE_FIXTURE(Fixture, "A color filter without HDR draws material shaders aside too") {
    state.render_target_formats = {rhi::TextureFormat::Depth32Float};
    start("[renderer]\nhdr = \"off\"");
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    const auto parameters = parameters_of(0.5f);
    std::array meshes{mesh(0)};
    meshes[0].shader = 1;
    meshes[0].shader_parameters = parameters;
    Frame frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes};
    draw(frame);
    const std::size_t made = state.pipelines.size() - 1;
    CHECK_FALSE(state.pipelines[made].color_target.has_value());

    frame.color_filter = core::Mat4{};
    const Calls calls = draw(frame);
    CHECK(std::ranges::count(calls, binding(made)) == 0);
    const bool aside = std::ranges::any_of(calls, [&](const std::string& call) {
        if (!call.starts_with("pipeline ")) {
            return false;
        }
        const rhi::PipelineDesc& desc = state.pipelines[std::stoul(call.substr(9))];
        return desc.instance_stride == 160 && desc.color_target.has_value();
    });
    CHECK(aside);
}

TEST_CASE_FIXTURE(Fixture, "Too many material parameters in one frame are left out, not fatal") {
    start();
    REQUIRE(renderer->load_material_shader("leaves", files.reader()).has_value());
    // 2 MB of blocks, each in 256 bytes.
    constexpr std::size_t k_room = 8192;
    std::vector<std::array<std::byte, 20>> parameters(k_room + 5, parameters_of(0.5f));
    std::vector<MeshDraw> meshes(parameters.size(), mesh(0));
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        meshes[index].shader = 1;
        meshes[index].shader_parameters = parameters[index];
    }
    const Frame frame{.size = k_size, .view = view_from({0, 0, 5}), .meshes = meshes};
    CHECK(std::ranges::count(draw(frame), "draw 0+3 x1") == k_room);
    // The next frame has room again.
    CHECK(std::ranges::count(draw(frame), "draw 0+3 x1") == k_room);
}
