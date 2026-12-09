// Runs the backend on this Mac's GPU, drawing into a Metal layer that no window shows, so it needs
// no display. The shaders are Metal Shading Language written here in the layout that
// DreamMetalShader.cmake gives Slang's output (ADR 0090), because a game's shaders are compiled by
// its own build.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/rhi/rhi.h"

#include <doctest/doctest.h>

#import <QuartzCore/CAMetalLayer.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string_view.
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_rhi_metal(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::rhi;

namespace {

constexpr platform::SurfaceSize k_size{64, 64};

// The uniform block at buffer 0, push constants at 1, texture slot 0 with its sampler, and a
// per-instance color at location 2 for the instanced pipeline.
constexpr std::string_view k_shaders = R"metal(#include <metal_stdlib>
using namespace metal;
struct Frame { float4 tint; };
struct Push { float4 offset; };
struct In { float3 position [[attribute(0)]]; float2 uv [[attribute(1)]]; };
struct InstancedIn {
    float3 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
    float4 color [[attribute(2)]];
};
struct Out { float4 position [[position]]; float2 uv; float4 color; };

[[vertex]] Out vertex_main(In in [[stage_in]], constant Push& push [[buffer(1)]]) {
    Out out;
    out.position = float4(in.position, 1.0) + push.offset;
    out.uv = in.uv;
    out.color = float4(1.0);
    return out;
}

[[vertex]] Out instanced_vertex(InstancedIn in [[stage_in]]) {
    Out out;
    out.position = float4(in.position, 1.0);
    out.uv = in.uv;
    out.color = in.color;
    return out;
}

[[fragment]] float4 fragment_main(Out in [[stage_in]], constant Frame& frame [[buffer(0)]],
                                  texture2d<float> base [[texture(0)]],
                                  sampler base_sampler [[sampler(0)]]) {
    return base.sample(base_sampler, in.uv) * frame.tint * in.color;
}
)metal";

// Writes the uniform block's color into storage slot 0's first element.
constexpr std::string_view k_compute = R"metal(// dream-metal threads 1 1 1
#include <metal_stdlib>
using namespace metal;
[[kernel]] void compute_main(uint3 index [[thread_position_in_grid]],
                             constant float4& color [[buffer(0)]],
                             device float4* out [[buffer(16)]]) {
    out[index.x] = color;
}
)metal";

struct Vertex {
    float position[3];
    float uv[2];
};

// Covers the whole target, so every pixel shows what the fragment shader gives.
constexpr std::array<Vertex, 3> k_triangle{{
    {{-1.0f, -1.0f, 0.5f}, {0.0f, 1.0f}},
    {{3.0f, -1.0f, 0.5f}, {2.0f, 1.0f}},
    {{-1.0f, 3.0f, 0.5f}, {0.0f, -1.0f}},
}};
constexpr std::array<std::uint16_t, 3> k_indices{0, 1, 2};
constexpr std::array<VertexAttribute, 2> k_attributes{
    VertexAttribute{0, VertexFormat::Float3, offsetof(Vertex, position)},
    VertexAttribute{1, VertexFormat::Float2, offsetof(Vertex, uv)},
};

std::span<const std::byte> bytes(std::string_view text) {
    return std::as_bytes(std::span(text.data(), text.size()));
}

template <typename T> std::span<const std::byte> bytes_of(const T& value) {
    return std::as_bytes(std::span(&value, 1));
}

std::unique_ptr<Device> make_device() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_rhi_metal(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    const std::vector<std::string> preference{"metal"};
    auto created = registry.create<Device>(preference, config);
    REQUIRE_MESSAGE(created.has_value(), created.error().message);
    return std::move(created.value().instance);
}

// A layer no window shows, which Metal still gives drawables for.
struct Layer {
    CAMetalLayer* layer = [CAMetalLayer layer];

    [[nodiscard]] platform::NativeWindow native() const {
        return platform::MetalLayer{(__bridge void*)layer};
    }
};

struct Scene {
    std::unique_ptr<Device> device = make_device();
    Layer layer;
    ShaderHandle vertex;
    ShaderHandle fragment;
    PipelineHandle pipeline;
    BufferHandle vertices;
    BufferHandle indices;

    Scene() {
        REQUIRE(device->attach_surface(layer.native(), k_size).has_value());
        const auto made_vertex = device->create_shader(ShaderStage::Vertex, bytes(k_shaders));
        REQUIRE_MESSAGE(made_vertex.has_value(), made_vertex.error().message);
        vertex = made_vertex.value();
        const auto made_fragment = device->create_shader(ShaderStage::Fragment, bytes(k_shaders));
        REQUIRE_MESSAGE(made_fragment.has_value(), made_fragment.error().message);
        fragment = made_fragment.value();
        pipeline = make_pipeline();
        vertices = device->create_buffer(BufferUsage::Vertex, std::as_bytes(std::span(k_triangle)))
                       .value();
        indices =
            device->create_buffer(BufferUsage::Index, std::as_bytes(std::span(k_indices))).value();
    }

    ~Scene() {
        device->destroy_buffer(vertices);
        device->destroy_buffer(indices);
        device->destroy_pipeline(pipeline);
        device->destroy_shader(vertex);
        device->destroy_shader(fragment);
    }

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    PipelineHandle make_pipeline(std::optional<TextureFormat> color_target = std::nullopt) {
        const auto made = device->create_pipeline(PipelineDesc{
            .vertex_shader = vertex,
            .fragment_shader = fragment,
            .vertex_stride = sizeof(Vertex),
            .attributes = k_attributes,
            .depth_test = false,
            .cull = CullMode::None,
            .color_target = color_target,
        });
        REQUIRE_MESSAGE(made.has_value(), made.error().message);
        return made.value();
    }

    // Draws the triangle with `tint`, reading `texture` at slot 0.
    void draw(CommandList& commands, PipelineHandle with, std::array<float, 4> tint,
              TextureHandle texture = {}) {
        commands.bind_pipeline(with);
        commands.bind_vertex_buffer(vertices);
        commands.bind_index_buffer(indices, IndexFormat::UInt16);
        commands.set_uniforms(bytes_of(tint));
        commands.push_constants(bytes_of(std::array<float, 4>{}));
        commands.bind_texture(texture);
        commands.draw_indexed(3);
    }

    // The middle pixel of the next frame `record` draws.
    std::array<std::uint8_t, 4> capture(auto record) {
        REQUIRE(device->capture_next_frame());
        const auto frame = device->begin_frame();
        REQUIRE_MESSAGE(frame.has_value(), frame.error().message);
        REQUIRE(frame.value() != nullptr);
        record(*frame.value());
        const auto ended = device->end_frame();
        REQUIRE_MESSAGE(ended.has_value(), ended.error().message);
        const std::optional<CapturedFrame> captured = device->take_captured_frame();
        REQUIRE(captured.has_value());
        CHECK(captured->width == k_size.width);
        CHECK(captured->height == k_size.height);
        const std::size_t at =
            (std::size_t{k_size.height / 2} * k_size.width + k_size.width / 2) * 4;
        std::array<std::uint8_t, 4> pixel{};
        std::memcpy(pixel.data(), captured->pixels.data() + at, 4);
        return pixel;
    }
};

} // namespace

TEST_CASE("Metal device loads Metal shaders and refuses other code") {
    auto device = make_device();
    CHECK(device->shader_file_suffix() == ".msl");
    CHECK(device->supports_compute());

    const auto vertex = device->create_shader(ShaderStage::Vertex, bytes(k_shaders));
    REQUIRE_MESSAGE(vertex.has_value(), vertex.error().message);
    device->destroy_shader(vertex.value());

    CHECK_FALSE(device->create_shader(ShaderStage::Vertex, bytes("not a shader")).has_value());
    // Compiles, but has no function for the stage asked for.
    CHECK_FALSE(device->create_shader(ShaderStage::Compute, bytes(k_shaders)).has_value());
    // A compute shader without the group size its build writes.
    const std::string headless(k_compute.substr(k_compute.find('\n') + 1));
    CHECK_FALSE(device->create_shader(ShaderStage::Compute, bytes(headless)).has_value());
}

TEST_CASE("Metal device takes the compressed formats of Apple GPUs") {
    auto device = make_device();
    CHECK(device->supports_texture_format(TextureFormat::Astc4x4Srgb));
    CHECK(device->supports_render_target(TextureFormat::Rg11B10Float));
    CHECK(device->supports_render_target(TextureFormat::Depth32Float));
    CHECK_FALSE(device->supports_render_target(TextureFormat::Bc7Srgb));

    // One 4x4 block, every level down to 1x1 being one block too.
    const std::vector<std::byte> blocks(16 * 3);
    const auto astc = device->create_texture(
        TextureDesc{.width = 4, .height = 4, .format = TextureFormat::Astc4x4Srgb, .mip_levels = 3},
        blocks);
    REQUIRE_MESSAGE(astc.has_value(), astc.error().message);
    device->destroy_texture(astc.value());

    CHECK_FALSE(device->create_texture(TextureDesc{.width = 0, .height = 4}, {}).has_value());
}

TEST_CASE("Metal device draws a frame, reading uniforms and push constants") {
    Scene scene;
    const auto pixel = scene.capture([&](CommandList& commands) {
        commands.begin_render_pass(ClearColor{0.0f, 0.0f, 1.0f, 1.0f});
        scene.draw(commands, scene.pipeline, {1.0f, 0.0f, 0.0f, 1.0f});
        commands.end_render_pass();
    });
    CHECK(pixel == std::array<std::uint8_t, 4>{255, 0, 0, 255});
}

TEST_CASE("Metal device draws into a texture and reads it in a later pass") {
    Scene scene;
    const TextureHandle target =
        scene.device
            ->create_texture(TextureDesc{.width = 8, .height = 8,
                                         .format = TextureFormat::Rgba8Unorm,
                                         .render_target = true},
                             {})
            .value();
    const PipelineHandle into_target = scene.make_pipeline(TextureFormat::Rgba8Unorm);
    const auto pixel = scene.capture([&](CommandList& commands) {
        commands.begin_render_pass(RenderTargets{.color = target,
                                                 .clear_color = ClearColor{0, 0, 0, 1}});
        scene.draw(commands, into_target, {0.0f, 1.0f, 0.0f, 1.0f});
        commands.end_render_pass();
        commands.begin_render_pass(ClearColor{});
        scene.draw(commands, scene.pipeline, {1.0f, 1.0f, 1.0f, 1.0f}, target);
        commands.end_render_pass();
    });
    CHECK(pixel == std::array<std::uint8_t, 4>{0, 255, 0, 255});
    scene.device->destroy_pipeline(into_target);
    scene.device->destroy_texture(target);
}

TEST_CASE("Metal device replaces a dynamic texture's rows between passes") {
    Scene scene;
    const std::array<std::byte, 4> black{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255}};
    const TextureHandle texture =
        scene.device
            ->create_texture(TextureDesc{.width = 1, .height = 1,
                                         .format = TextureFormat::Rgba8Unorm, .dynamic = true},
                             black)
            .value();
    const std::array<std::byte, 4> blue{std::byte{0}, std::byte{0}, std::byte{255},
                                        std::byte{255}};
    const auto pixel = scene.capture([&](CommandList& commands) {
        commands.update_texture(texture, 0, blue);
        commands.begin_render_pass(ClearColor{});
        scene.draw(commands, scene.pipeline, {1.0f, 1.0f, 1.0f, 1.0f}, texture);
        commands.end_render_pass();
    });
    CHECK(pixel == std::array<std::uint8_t, 4>{0, 0, 255, 255});
    scene.device->destroy_texture(texture);
}

TEST_CASE("Metal device draws instances a compute shader wrote") {
    Scene scene;
    Device& device = *scene.device;
    const auto compute_shader = device.create_shader(ShaderStage::Compute, bytes(k_compute));
    REQUIRE_MESSAGE(compute_shader.has_value(), compute_shader.error().message);
    const auto compute = device.create_compute_pipeline(compute_shader.value());
    REQUIRE_MESSAGE(compute.has_value(), compute.error().message);

    const auto instanced_vertex = [&] {
        std::string source(k_shaders);
        // The same code, with the instanced function as the stage's entry point.
        const std::string_view from = "vertex_main(In";
        source.replace(source.find(from), from.size(), "unused_main(In");
        const std::string_view instanced = "instanced_vertex(";
        source.replace(source.find(instanced), instanced.size(), "vertex_main(");
        return device.create_shader(ShaderStage::Vertex, bytes(source));
    }();
    REQUIRE_MESSAGE(instanced_vertex.has_value(), instanced_vertex.error().message);
    constexpr std::array<VertexAttribute, 1> k_instance{
        VertexAttribute{2, VertexFormat::Float4, 0}};
    const auto pipeline = device.create_pipeline(PipelineDesc{
        .vertex_shader = instanced_vertex.value(),
        .fragment_shader = scene.fragment,
        .vertex_stride = sizeof(Vertex),
        .attributes = k_attributes,
        .instance_stride = 16,
        .instance_attributes = k_instance,
        .depth_test = false,
        .cull = CullMode::None,
    });
    REQUIRE_MESSAGE(pipeline.has_value(), pipeline.error().message);

    const std::array<std::byte, 16> zeros{};
    const auto made_storage = device.create_buffer(BufferUsage::Storage, zeros);
    REQUIRE_MESSAGE(made_storage.has_value(), made_storage.error().message);
    const BufferHandle storage = made_storage.value();
    const auto pixel = scene.capture([&](CommandList& commands) {
        commands.set_uniforms(bytes_of(std::array<float, 4>{1.0f, 0.0f, 1.0f, 1.0f}));
        commands.bind_storage_buffer(0, storage);
        commands.dispatch(compute.value(), {1, 1, 1});
        commands.bind_storage_buffer(0, BufferHandle{});
        commands.begin_render_pass(ClearColor{});
        commands.bind_pipeline(pipeline.value());
        commands.bind_vertex_buffer(scene.vertices);
        commands.bind_index_buffer(scene.indices, IndexFormat::UInt16);
        commands.set_uniforms(bytes_of(std::array<float, 4>{1.0f, 1.0f, 1.0f, 1.0f}));
        commands.bind_instance_buffer(storage, 0);
        commands.draw_indexed_instanced(0, 3, 1);
        commands.end_render_pass();
    });
    CHECK(pixel == std::array<std::uint8_t, 4>{255, 0, 255, 255});

    device.destroy_buffer(storage);
    device.destroy_pipeline(pipeline.value());
    device.destroy_pipeline(compute.value());
    device.destroy_shader(instanced_vertex.value());
    device.destroy_shader(compute_shader.value());
}

TEST_CASE("Metal device measures how long the GPU takes for each frame") {
    Scene scene;
    for (int i = 0; i < 3; ++i) {
        scene.capture([&](CommandList& commands) {
            commands.begin_render_pass(ClearColor{});
            scene.draw(commands, scene.pipeline, {1.0f, 1.0f, 1.0f, 1.0f});
            commands.end_render_pass();
        });
    }
    // Captured frames wait for the GPU, so their times are in.
    const std::optional<double> seconds = scene.device->take_gpu_frame_seconds();
    REQUIRE(seconds.has_value());
    CHECK(*seconds > 0.0);
    CHECK(*seconds < 1.0);
}
