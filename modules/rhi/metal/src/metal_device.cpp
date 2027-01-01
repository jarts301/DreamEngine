// The metal graphics backend (ADR 0090), in Objective-C++ with automatic reference counting: the
// Metal objects in the structures below are released when the structures are.

#include "dream/core/assert.h"
#include "dream/core/config.h"
#include "dream/core/handle.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/core/profile.h"
#include "dream/rhi/rhi.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <TargetConditionals.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dream::modules {
namespace {

using namespace rhi;

// A compiled Metal library starts with these four bytes.
constexpr std::string_view k_metal_library_magic = "MTLB";

// Where shaders find their inputs (ADR 0090). Slang gives each Metal resource its DirectX
// register's number, so these follow ADR 0013 and 0027: the uniform block at buffer 0, push
// constants at 1 and the per-draw block at 2; texture slot n at texture n with sampler n. Storage
// buffers, which Slang would put at their u or t register's number, are moved to buffer 16 and on
// when shaders are built, by DreamMetalShader.cmake. Vertices and instances come last, where
// nothing else is.
constexpr NSUInteger k_uniform_index = 0;
constexpr NSUInteger k_push_constant_index = 1;
constexpr NSUInteger k_draw_uniform_index = 2;
constexpr NSUInteger k_storage_index = 16;
constexpr NSUInteger k_instance_index = 29;
constexpr NSUInteger k_vertex_index = 30;

// The window is drawn into an sRGB view of its layer, as Vulkan's sRGB surface is.
constexpr MTLPixelFormat k_window_format = MTLPixelFormatBGRA8Unorm_sRGB;
constexpr MTLPixelFormat k_depth_format = MTLPixelFormatDepth32Float;

// Frames the CPU may record while the GPU draws earlier ones, each with its own memory.
constexpr std::size_t k_frames_in_flight = 3;

// Constants, per-draw blocks and texture rows are copied into blocks of memory each frame, at
// offsets Metal accepts for any buffer argument.
constexpr std::size_t k_upload_block_bytes = 1024 * 1024;
constexpr std::size_t k_upload_alignment = 256;

// How many measured frames are kept for take_gpu_frame_seconds before the oldest are dropped.
constexpr std::size_t k_kept_gpu_frame_times = 16;

core::Error invalid(std::string_view message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::string(message)};
}

core::Error metal_error(std::string_view action, NSError* error) {
    const char* const text =
        error != nil ? [[error localizedDescription] UTF8String] : "no reason given";
    return core::Error{core::ErrorCode::Unknown, std::format("{} failed: {}", action, text)};
}

std::size_t align_up(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

MTLPixelFormat to_metal(TextureFormat format) {
    switch (format) {
    case TextureFormat::Rgba8Srgb:
        return MTLPixelFormatRGBA8Unorm_sRGB;
    case TextureFormat::Rgba8Unorm:
        return MTLPixelFormatRGBA8Unorm;
    // iOS has BC7 from 16.4 on, past the engine's oldest iOS.
    case TextureFormat::Bc7Srgb:
        if (@available(macOS 11.0, iOS 16.4, *)) {
            return MTLPixelFormatBC7_RGBAUnorm_sRGB;
        }
        return MTLPixelFormatInvalid;
    case TextureFormat::Bc7Unorm:
        if (@available(macOS 11.0, iOS 16.4, *)) {
            return MTLPixelFormatBC7_RGBAUnorm;
        }
        return MTLPixelFormatInvalid;
    case TextureFormat::Astc4x4Srgb:
        return MTLPixelFormatASTC_4x4_sRGB;
    case TextureFormat::Astc4x4Unorm:
        return MTLPixelFormatASTC_4x4_LDR;
    case TextureFormat::Rgba16Float:
        return MTLPixelFormatRGBA16Float;
    case TextureFormat::Rg11B10Float:
        return MTLPixelFormatRG11B10Float;
    case TextureFormat::Depth32Float:
        return MTLPixelFormatDepth32Float;
    case TextureFormat::Rgba32Float:
        return MTLPixelFormatRGBA32Float;
    }
    return MTLPixelFormatInvalid;
}

MTLVertexFormat to_metal(VertexFormat format) {
    switch (format) {
    case VertexFormat::Float2:
        return MTLVertexFormatFloat2;
    case VertexFormat::Float3:
        return MTLVertexFormatFloat3;
    case VertexFormat::Float4:
        return MTLVertexFormatFloat4;
    case VertexFormat::UByte4Norm:
        return MTLVertexFormatUChar4Normalized;
    }
    return MTLVertexFormatInvalid;
}

struct BufferResource {
    id<MTLBuffer> buffer;
    bool storage = false;
    // Whether update_buffer replaces what it holds (ADR 0198).
    bool dynamic = false;
};

struct TextureResource {
    id<MTLTexture> texture;
    TextureFormat format = TextureFormat::Rgba8Srgb;
    platform::SurfaceSize size;
    bool render_target = false;
    // Its rows can be replaced with update_texture (ADR 0037).
    bool dynamic = false;
};

struct ShaderResource {
    id<MTLFunction> function;
    ShaderStage stage = ShaderStage::Vertex;
    // A compute shader's group size, which Metal takes at dispatch.
    MTLSize threads = MTLSizeMake(1, 1, 1);
};

struct PipelineResource {
    id<MTLRenderPipelineState> state;
    id<MTLDepthStencilState> depth;
    MTLCullMode cull = MTLCullModeBack;
    MTLPrimitiveType primitive = MTLPrimitiveTypeTriangle;
    float depth_bias = 0.0f;
    float slope_depth_bias = 0.0f;
    bool instanced = false;
    std::optional<TextureFormat> color_target;
    std::optional<TextureFormat> depth_target;
    // Only in a compute pipeline, which has nothing else.
    id<MTLComputePipelineState> compute;
    MTLSize threads = MTLSizeMake(1, 1, 1);
};

// Memory one frame copies into, kept until the GPU has drawn it.
struct FrameMemory {
    // For draw_vertices, bind_frame_geometry and bind_instances.
    id<MTLBuffer> geometry;
    std::size_t geometry_used = 0;
    // For constants, per-draw blocks and texture rows: blocks are added as a frame needs them, and
    // kept for later frames.
    std::vector<id<MTLBuffer>> uploads;
    std::size_t upload_block = 0;
    std::size_t upload_used = 0;
};

// Where a block of data was copied for this frame.
struct Uploaded {
    id<MTLBuffer> buffer;
    std::size_t offset = 0;
};

// A graphics device on Metal. Metal tracks which resources the GPU still uses and orders the
// passes that write and read them, much as Direct3D 11 does, so this backend is shorter than the
// Vulkan one.
class MetalDevice final : public Device, private CommandList {
public:
    MetalDevice() = default;
    MetalDevice(const MetalDevice&) = delete;
    MetalDevice& operator=(const MetalDevice&) = delete;

    ~MetalDevice() override {
        @autoreleasepool {
            warn_about_leftovers();
            if (m_frames_free == nil) {
                // Without a GPU, nothing was made.
                return;
            }
            // Waits for the frames in flight, whose completion handlers point here.
            for (std::size_t i = 0; i < k_frames_in_flight; ++i) {
                dispatch_semaphore_wait(m_frames_free, DISPATCH_TIME_FOREVER);
            }
            for (std::size_t i = 0; i < k_frames_in_flight; ++i) {
                dispatch_semaphore_signal(m_frames_free);
            }
        }
    }

    [[nodiscard]] core::Result<void> initialize(const core::Config& /*config*/) {
        @autoreleasepool {
            m_device = MTLCreateSystemDefaultDevice();
            if (m_device == nil) {
                return core::Error{core::ErrorCode::Unknown, "This machine has no Metal GPU"};
            }
            m_queue = [m_device newCommandQueue];
            if (m_queue == nil) {
                return core::Error{core::ErrorCode::Unknown,
                                   "Could not make a Metal command queue"};
            }
            m_gpu_name = [[m_device name] UTF8String];
            DREAM_LOG_INFO("Metal device: {}", m_gpu_name);
            m_frames_free = dispatch_semaphore_create(static_cast<long>(k_frames_in_flight));

            for (FrameMemory& frame : m_frames) {
                frame.geometry = [m_device newBufferWithLength:k_max_frame_vertex_bytes
                                                       options:MTLResourceStorageModeShared];
                if (frame.geometry == nil) {
                    return core::Error{core::ErrorCode::OutOfMemory,
                                       "Could not make the per-frame vertex memory"};
                }
            }
            create_samplers();
            // Bound at storage slots nothing is bound at, as Metal's validation wants every buffer
            // a shader declares bound, even one it doesn't read then, such as GPU particles'
            // trails when there are none.
            m_empty_storage = [m_device newBufferWithLength:k_upload_alignment
                                                    options:MTLResourceStorageModeShared];

            constexpr std::array k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255},
                                               std::byte{255}};
            core::Result<TextureResource> white = upload_texture(
                TextureDesc{.width = 1, .height = 1, .generate_mipmaps = false}, k_white_pixel);
            if (!white.has_value()) {
                return white.error();
            }
            m_white_texture = std::move(white).value();

            // The shadow slot's default: a depth at the far plane, so every comparison passes.
            core::Result<TextureResource> far_depth = upload_texture(
                TextureDesc{.width = 1, .height = 1, .format = TextureFormat::Depth32Float,
                            .render_target = true},
                {});
            if (!far_depth.has_value()) {
                return far_depth.error();
            }
            m_far_depth_texture = std::move(far_depth).value();
            MTLRenderPassDescriptor* const clear = [MTLRenderPassDescriptor renderPassDescriptor];
            clear.depthAttachment.texture = m_far_depth_texture.texture;
            clear.depthAttachment.loadAction = MTLLoadActionClear;
            clear.depthAttachment.clearDepth = 1.0;
            clear.depthAttachment.storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> commands = [m_queue commandBuffer];
            [[commands renderCommandEncoderWithDescriptor:clear] endEncoding];
            [commands commit];
            return {};
        }
    }

    core::Result<void> attach_surface(const platform::NativeWindow& window,
                                      platform::SurfaceSize size) override {
        @autoreleasepool {
            detach_surface();
            const auto* const metal = std::get_if<platform::MetalLayer>(&window);
            if (metal == nullptr || metal->layer == nullptr) {
                return invalid("Metal needs a window with a Metal layer here");
            }
            CAMetalLayer* const layer = (__bridge CAMetalLayer*)metal->layer;
            layer.device = m_device;
            layer.pixelFormat = k_window_format;
            layer.framebufferOnly = YES;
            layer.maximumDrawableCount = 3;
#if TARGET_OS_OSX
            layer.displaySyncEnabled = m_vsync ? YES : NO;
#endif
            m_layer = layer;
            m_was_attached = true;
            m_requested_size = size;
            m_needs_resize = true;
            return {};
        }
    }

    // Macs show a frame at once with displaySyncEnabled off, where the screen allows it. iPhones
    // always wait for the screen's refresh: Core Animation has no such setting there (ADR 0107).
    bool set_vsync(bool enabled) override {
#if TARGET_OS_OSX
        m_vsync = enabled;
        if (m_layer != nil) {
            m_layer.displaySyncEnabled = enabled ? YES : NO;
        }
        return true;
#else
        return enabled;
#endif
    }

    void detach_surface() override {
        m_layer = nil;
        m_depth_target = nil;
        m_extent = {};
    }

    void resize_surface(platform::SurfaceSize size) override {
        if (size != m_requested_size) {
            m_requested_size = size;
            m_needs_resize = true;
        }
    }

    std::string_view gpu_name() const override {
        return m_gpu_name;
    }

    // Apple's GPUs share the computer's memory, so they have none of their own.
    DeviceFeatures features() const override {
        DeviceFeatures features;
        if (@available(macOS 11.0, iOS 14.0, *)) {
            features.ray_tracing = m_device.supportsRaytracing;
        }
        if (@available(macOS 13.0, iOS 16.0, *)) {
            features.mesh_shaders = [m_device supportsFamily:MTLGPUFamilyApple7] ||
                                    [m_device supportsFamily:MTLGPUFamilyMac2];
        }
        return features;
    }

    std::string_view shader_file_suffix() const override {
        return ".msl";
    }

    // ASTC needs an Apple GPU, as every Mac with Apple silicon and every iPhone has; BC7, a Mac or
    // an iPhone or iPad from 2023 on.
    bool supports_texture_format(TextureFormat format) const override {
        if (is_render_target_only(format)) {
            return false;
        }
        if (format == TextureFormat::Bc7Srgb || format == TextureFormat::Bc7Unorm) {
            if (@available(macOS 11.0, iOS 16.4, *)) {
                return m_device.supportsBCTextureCompression;
            }
            return false;
        }
        if (format == TextureFormat::Astc4x4Srgb || format == TextureFormat::Astc4x4Unorm) {
            return [m_device supportsFamily:MTLGPUFamilyApple2];
        }
        return true;
    }

    // Every Apple GPU draws into, and filters, all of these.
    bool supports_render_target(TextureFormat format) const override {
        return !is_compressed(format) && format != TextureFormat::Rgba32Float;
    }

    bool supports_indirect_draws() const override {
        if (@available(macOS 10.15, iOS 13.0, *)) {
            return [m_device supportsFamily:MTLGPUFamilyApple3] ||
                   [m_device supportsFamily:MTLGPUFamilyMac2];
        }
        return false;
    }

    bool supports_compute() const override {
        return true;
    }

    std::optional<MemoryUsage> memory_usage() override {
        MemoryUsage usage{.used_bytes = m_device.currentAllocatedSize};
        if (@available(macOS 10.12, iOS 16.0, *)) {
            usage.budget_bytes = m_device.recommendedMaxWorkingSetSize;
        }
        return usage;
    }

    std::optional<double> take_gpu_frame_seconds() override {
        const std::lock_guard lock(m_timing_mutex);
        if (m_gpu_frame_seconds.empty()) {
            return std::nullopt;
        }
        const double seconds = m_gpu_frame_seconds.front();
        m_gpu_frame_seconds.pop_front();
        return seconds;
    }

    bool capture_next_frame() override {
        m_capture_requested = true;
        return true;
    }

    std::optional<CapturedFrame> take_captured_frame() override {
        return std::exchange(m_captured, std::nullopt);
    }

    core::Result<BufferHandle> create_buffer(BufferUsage usage,
                                             std::span<const std::byte> contents) override {
        @autoreleasepool {
            if (contents.empty()) {
                return invalid("A buffer can't be empty");
            }
            const bool storage = usage == BufferUsage::Storage;
            if (storage && contents.size() % k_storage_element_size != 0) {
                return invalid("A storage buffer holds 16-byte elements");
            }
            // Apple GPUs share memory with the CPU, so a shared buffer is read where it lies.
            id<MTLBuffer> buffer = [m_device newBufferWithBytes:contents.data()
                                                         length:contents.size()
                                                        options:MTLResourceStorageModeShared];
            if (buffer == nil) {
                return core::Error{core::ErrorCode::OutOfMemory, "Could not make a buffer"};
            }
            return handle_cast<BufferTag>(
                m_buffers.create(BufferResource{.buffer = buffer,
                                                .storage = storage,
                                                .dynamic = usage == BufferUsage::DynamicVertex}));
        }
    }

    core::Result<TextureHandle> create_texture(const TextureDesc& desc,
                                               std::span<const std::byte> pixels) override {
        @autoreleasepool {
            core::Result<TextureResource> texture = upload_texture(desc, pixels);
            if (!texture.has_value()) {
                return texture.error();
            }
            return handle_cast<TextureTag>(m_textures.create(std::move(texture).value()));
        }
    }

    // The code is a stage's Metal library, which DreamMetalShader.cmake compiles where the build
    // has Metal's compiler, or else its Metal Shading Language, compiled here. A compute shader's
    // starts with its group size, in a line of text.
    core::Result<ShaderHandle> create_shader(ShaderStage stage,
                                             std::span<const std::byte> code) override {
        DREAM_PROFILE_ZONE("Create shader");
        @autoreleasepool {
            std::string_view body(reinterpret_cast<const char*>(code.data()), code.size());
            ShaderResource resource{.stage = stage};
            if (stage == ShaderStage::Compute) {
                core::Result<MTLSize> threads = read_threads(body);
                if (!threads.has_value()) {
                    return threads.error();
                }
                resource.threads = threads.value();
                const std::size_t line_end = body.find('\n');
                body.remove_prefix(line_end == std::string_view::npos ? body.size()
                                                                       : line_end + 1);
            }

            NSError* error = nil;
            id<MTLLibrary> library = nil;
            if (body.starts_with(k_metal_library_magic)) {
                dispatch_data_t data = dispatch_data_create(body.data(), body.size(), nullptr,
                                                            DISPATCH_DATA_DESTRUCTOR_DEFAULT);
                library = [m_device newLibraryWithData:data error:&error];
                if (library == nil) {
                    return metal_error("Loading a Metal shader library", error);
                }
            } else if (body.find("#include <metal_stdlib>") != std::string_view::npos) {
                NSString* const source =
                    [[NSString alloc] initWithBytes:body.data()
                                             length:body.size()
                                           encoding:NSUTF8StringEncoding];
                MTLCompileOptions* const options = [MTLCompileOptions new];
                // Floating point as the other backends compute it: fast math may reorder and
                // drop the handling of infinities and NaNs, which pictures compared across
                // backends show.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                options.fastMathEnabled = NO;
#pragma clang diagnostic pop
                library = [m_device newLibraryWithSource:source options:options error:&error];
                if (library == nil) {
                    return metal_error("Compiling a Metal shader", error);
                }
            } else {
                return invalid("Shader code is neither a Metal library nor Metal source");
            }
            NSString* const entry = stage == ShaderStage::Vertex     ? @"vertex_main"
                                    : stage == ShaderStage::Fragment ? @"fragment_main"
                                                                     : @"compute_main";
            resource.function = [library newFunctionWithName:entry];
            if (resource.function == nil) {
                return invalid(std::format("The Metal shader has no {} function",
                                           [entry UTF8String]));
            }
            return handle_cast<ShaderTag>(m_shaders.create(std::move(resource)));
        }
    }

    core::Result<PipelineHandle> create_pipeline(const PipelineDesc& desc) override {
        DREAM_PROFILE_ZONE("Create pipeline");
        @autoreleasepool {
            if (!m_was_attached) {
                return invalid("A pipeline needs a surface to have been attached");
            }
            if (const auto problem = pipeline_problem(desc)) {
                return invalid(*problem);
            }
            if (desc.color_target.has_value() && !supports_render_target(*desc.color_target)) {
                return invalid("This device can't draw into the pipeline's color format");
            }
            const ShaderResource* const vertex =
                m_shaders.get(handle_cast<ShaderResource>(desc.vertex_shader));
            const ShaderResource* const fragment =
                m_shaders.get(handle_cast<ShaderResource>(desc.fragment_shader));
            if (vertex == nullptr || vertex->stage != ShaderStage::Vertex ||
                (desc.fragment_shader.is_valid() &&
                 (fragment == nullptr || fragment->stage != ShaderStage::Fragment))) {
                return invalid("A pipeline needs valid shaders, one per stage");
            }

            MTLRenderPipelineDescriptor* const state = [MTLRenderPipelineDescriptor new];
            state.vertexFunction = vertex->function;
            state.fragmentFunction = fragment != nullptr ? fragment->function : nil;

            // Attributes are matched to the shader's inputs by location, which Slang writes as
            // [[attribute(n)]].
            if (!desc.attributes.empty() || !desc.instance_attributes.empty()) {
                MTLVertexDescriptor* const vertices = [MTLVertexDescriptor vertexDescriptor];
                const auto add = [&](std::span<const VertexAttribute> from, NSUInteger index) {
                    for (const VertexAttribute& attribute : from) {
                        MTLVertexAttributeDescriptor* const out =
                            vertices.attributes[attribute.location];
                        out.format = to_metal(attribute.format);
                        out.offset = attribute.offset;
                        out.bufferIndex = index;
                    }
                };
                add(desc.attributes, k_vertex_index);
                add(desc.instance_attributes, k_instance_index);
                if (!desc.attributes.empty()) {
                    vertices.layouts[k_vertex_index].stride = desc.vertex_stride;
                    vertices.layouts[k_vertex_index].stepFunction = MTLVertexStepFunctionPerVertex;
                }
                if (!desc.instance_attributes.empty()) {
                    vertices.layouts[k_instance_index].stride = desc.instance_stride;
                    vertices.layouts[k_instance_index].stepFunction =
                        MTLVertexStepFunctionPerInstance;
                }
                state.vertexDescriptor = vertices;
            }

            const bool window = !desc.color_target.has_value() && !desc.depth_target.has_value();
            if (window || desc.color_target.has_value()) {
                MTLRenderPipelineColorAttachmentDescriptor* const color = state.colorAttachments[0];
                color.pixelFormat = window ? k_window_format : to_metal(*desc.color_target);
                color.blendingEnabled = desc.blend != BlendMode::Opaque;
                color.sourceRGBBlendFactor = desc.blend == BlendMode::Alpha
                                                 ? MTLBlendFactorSourceAlpha
                                                 : MTLBlendFactorOne;
                color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                color.rgbBlendOperation = MTLBlendOperationAdd;
                color.sourceAlphaBlendFactor = MTLBlendFactorOne;
                color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                color.alphaBlendOperation = MTLBlendOperationAdd;
            }
            if (window || desc.depth_target.has_value()) {
                state.depthAttachmentPixelFormat = k_depth_format;
            }
            state.inputPrimitiveTopology = desc.topology == PrimitiveTopology::Lines
                                               ? MTLPrimitiveTopologyClassLine
                                               : MTLPrimitiveTopologyClassTriangle;

            NSError* error = nil;
            PipelineResource resource;
            resource.state = [m_device newRenderPipelineStateWithDescriptor:state error:&error];
            if (resource.state == nil) {
                return metal_error("Creating a pipeline (do the attributes match the vertex "
                                   "shader's inputs?)",
                                   error);
            }

            MTLDepthStencilDescriptor* const depth = [MTLDepthStencilDescriptor new];
            depth.depthCompareFunction = !desc.depth_test ? MTLCompareFunctionAlways
                                         : desc.depth_compare == DepthCompare::Always
                                             ? MTLCompareFunctionAlways
                                             : MTLCompareFunctionLess;
            depth.depthWriteEnabled = desc.depth_test && desc.depth_write;
            resource.depth = [m_device newDepthStencilStateWithDescriptor:depth];

            resource.cull = desc.cull == CullMode::Back    ? MTLCullModeBack
                            : desc.cull == CullMode::Front ? MTLCullModeFront
                                                           : MTLCullModeNone;
            resource.primitive = desc.topology == PrimitiveTopology::Lines
                                     ? MTLPrimitiveTypeLine
                                     : MTLPrimitiveTypeTriangle;
            resource.depth_bias = desc.depth_bias;
            resource.slope_depth_bias = desc.slope_depth_bias;
            resource.instanced = !desc.instance_attributes.empty();
            resource.color_target = desc.color_target;
            resource.depth_target = desc.depth_target;
            return handle_cast<PipelineTag>(m_pipelines.create(std::move(resource)));
        }
    }

    core::Result<PipelineHandle> create_compute_pipeline(ShaderHandle compute_shader) override {
        DREAM_PROFILE_ZONE("Create compute pipeline");
        @autoreleasepool {
            const ShaderResource* const shader =
                m_shaders.get(handle_cast<ShaderResource>(compute_shader));
            if (shader == nullptr || shader->stage != ShaderStage::Compute) {
                return invalid("A compute pipeline needs a compute shader");
            }
            NSError* error = nil;
            PipelineResource resource;
            resource.compute = [m_device newComputePipelineStateWithFunction:shader->function
                                                                       error:&error];
            if (resource.compute == nil) {
                return metal_error("Creating a compute pipeline", error);
            }
            const MTLSize& threads = shader->threads;
            if (threads.width * threads.height * threads.depth >
                resource.compute.maxTotalThreadsPerThreadgroup) {
                return invalid("The compute shader's groups have more threads than this GPU runs "
                               "together");
            }
            resource.threads = threads;
            return handle_cast<PipelineTag>(m_pipelines.create(std::move(resource)));
        }
    }

    // A command buffer keeps what it uses alive until the GPU is done with it, so nothing waits.
    void destroy_buffer(BufferHandle buffer) override {
        m_buffers.destroy(handle_cast<BufferResource>(buffer));
    }

    void destroy_texture(TextureHandle texture) override {
        m_textures.destroy(handle_cast<TextureResource>(texture));
    }

    void destroy_shader(ShaderHandle shader) override {
        m_shaders.destroy(handle_cast<ShaderResource>(shader));
    }

    void destroy_pipeline(PipelineHandle pipeline) override {
        m_pipelines.destroy(handle_cast<PipelineResource>(pipeline));
    }

    core::Result<CommandList*> begin_frame() override {
        DREAM_VERIFY(!m_in_frame, "begin_frame called twice");
        const auto no_frame = static_cast<CommandList*>(nullptr);
        @autoreleasepool {
            if (m_layer == nil) {
                return no_frame;
            }
            if (m_needs_resize) {
                if (auto resized = resize_targets(); !resized.has_value()) {
                    return resized.error();
                }
            }
            // A minimized window has no size, so its frames are skipped until it gets one again.
            if (m_extent.width == 0 || m_extent.height == 0) {
                return no_frame;
            }

            dispatch_semaphore_wait(m_frames_free, DISPATCH_TIME_FOREVER);
            if (m_capture_requested) {
                m_layer.framebufferOnly = NO;
            }
            m_drawable = [m_layer nextDrawable];
            if (m_drawable == nil) {
                // The system has none to give right now, such as while the app is hidden.
                dispatch_semaphore_signal(m_frames_free);
                return no_frame;
            }
            m_commands = [m_queue commandBuffer];

            m_frame_index = (m_frame_index + 1) % k_frames_in_flight;
            FrameMemory& frame = m_frames[m_frame_index];
            frame.geometry_used = 0;
            frame.upload_block = 0;
            frame.upload_used = 0;

            m_in_frame = true;
            m_storage = {};
            m_vertex_buffer = {};
            m_instance_buffer = {};
            m_index_buffer = {};
            m_uniforms = {};
            m_push_constants = {};
            m_draw_uniforms = {};
            return static_cast<CommandList*>(this);
        }
    }

    core::Result<void> end_frame() override {
        DREAM_VERIFY(m_in_frame, "end_frame called without begin_frame");
        DREAM_VERIFY(!m_in_pass, "The render pass was not ended");
        @autoreleasepool {
            m_in_frame = false;
            end_encoders();

            id<MTLBuffer> capture;
            const platform::SurfaceSize captured_size = m_extent;
            if (m_capture_requested) {
                m_capture_requested = false;
                capture = copy_for_capture(m_drawable.texture);
            }

            [m_commands presentDrawable:m_drawable];
            // The handler runs on another thread when the GPU is done with the frame.
            dispatch_semaphore_t const frames_free = m_frames_free;
            MetalDevice* const self = this;
            [m_commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
              self->record_gpu_time(done);
              dispatch_semaphore_signal(frames_free);
            }];
            [m_commands commit];

            std::optional<core::Error> error = std::exchange(m_frame_error, std::nullopt);
            if (capture != nil) {
                [m_commands waitUntilCompleted];
                read_capture(capture, captured_size);
                m_layer.framebufferOnly = YES;
            }
            if (!error.has_value() && m_commands.status == MTLCommandBufferStatusError) {
                error = metal_error("Drawing a frame", m_commands.error);
            }
            m_commands = nil;
            m_drawable = nil;
            if (error.has_value()) {
                return *error;
            }
            return {};
        }
    }

private:
    void create_samplers() {
        MTLSamplerDescriptor* const sampler = [MTLSamplerDescriptor new];
        sampler.minFilter = MTLSamplerMinMagFilterLinear;
        sampler.magFilter = MTLSamplerMinMagFilterLinear;
        sampler.mipFilter = MTLSamplerMipFilterLinear;
        sampler.sAddressMode = MTLSamplerAddressModeRepeat;
        sampler.tAddressMode = MTLSamplerAddressModeRepeat;
        sampler.rAddressMode = MTLSamplerAddressModeRepeat;
        id<MTLSamplerState> repeating = [m_device newSamplerStateWithDescriptor:sampler];
        sampler.sAddressMode = MTLSamplerAddressModeClampToEdge;
        sampler.tAddressMode = MTLSamplerAddressModeClampToEdge;
        sampler.rAddressMode = MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> clamped = [m_device newSamplerStateWithDescriptor:sampler];
        sampler.mipFilter = MTLSamplerMipFilterNotMipmapped;
        sampler.compareFunction = MTLCompareFunctionLessEqual;
        id<MTLSamplerState> comparing = [m_device newSamplerStateWithDescriptor:sampler];
        // One sampler per slot, as ADR 0027 lists them.
        for (std::uint32_t slot = 0; slot < k_texture_slots; ++slot) {
            switch (slot_sampler(slot)) {
            case SlotSampler::Repeat:
                m_samplers[slot] = repeating;
                break;
            case SlotSampler::Clamp:
                m_samplers[slot] = clamped;
                break;
            case SlotSampler::ShadowCompare:
                m_samplers[slot] = comparing;
                break;
            }
        }
    }

    // The group size DreamMetalShader.cmake writes on a compute shader's first line.
    static core::Result<MTLSize> read_threads(std::string_view text) {
        constexpr std::string_view k_prefix = "// dream-metal threads ";
        if (!text.starts_with(k_prefix)) {
            return invalid("A Metal compute shader must start with its group size, as "
                           "DreamMetalShader.cmake writes it");
        }
        text.remove_prefix(k_prefix.size());
        std::array<NSUInteger, 3> size{};
        for (NSUInteger& value : size) {
            while (!text.empty() && text.front() == ' ') {
                text.remove_prefix(1);
            }
            const auto [end, error] =
                std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || value == 0) {
                return invalid("A Metal compute shader's group size can't be read");
            }
            text.remove_prefix(static_cast<std::size_t>(end - text.data()));
        }
        return MTLSizeMake(size[0], size[1], size[2]);
    }

    core::Result<TextureResource> upload_texture(const TextureDesc& desc,
                                                 std::span<const std::byte> pixels) {
        if (const auto problem = texture_problem(desc, pixels.size())) {
            return invalid(*problem);
        }
        if (desc.render_target) {
            return create_render_target(desc);
        }
        if (!supports_texture_format(desc.format)) {
            return invalid("This device doesn't support the texture's format");
        }

        const bool mipmaps = generates_mipmaps(desc);
        MTLTextureDescriptor* const texture_desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:to_metal(desc.format)
                                                               width:desc.width
                                                              height:desc.height
                                                           mipmapped:NO];
        texture_desc.mipmapLevelCount =
            mipmaps ? full_mip_chain(desc.width, desc.height) : desc.mip_levels;
        texture_desc.usage = MTLTextureUsageShaderRead;
        // In memory the CPU shares, so its levels are written here; a dynamic texture's later
        // rows are copied in by the GPU, in order with the frame's passes.
        texture_desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [m_device newTextureWithDescriptor:texture_desc];
        if (texture == nil) {
            return core::Error{core::ErrorCode::OutOfMemory, "Could not make a texture"};
        }

        std::size_t offset = 0;
        for (std::uint32_t level = 0; level < desc.mip_levels; ++level) {
            const std::uint32_t width = mip_size(desc.width, level);
            const std::uint32_t height = mip_size(desc.height, level);
            const std::size_t row_bytes = is_compressed(desc.format)
                                              ? texture_level_bytes(desc.format, width, 4)
                                              : texture_level_bytes(desc.format, width, 1);
            [texture replaceRegion:MTLRegionMake2D(0, 0, width, height)
                       mipmapLevel:level
                         withBytes:pixels.data() + offset
                       bytesPerRow:row_bytes];
            offset += texture_level_bytes(desc.format, width, height);
        }
        if (mipmaps) {
            id<MTLCommandBuffer> commands = [m_queue commandBuffer];
            id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
            [blit generateMipmapsForTexture:texture];
            [blit endEncoding];
            [commands commit];
        }
        return TextureResource{.texture = texture,
                               .format = desc.format,
                               .size = {desc.width, desc.height},
                               .dynamic = desc.dynamic};
    }

    core::Result<TextureResource> create_render_target(const TextureDesc& desc) {
        if (!supports_render_target(desc.format)) {
            return invalid("This device can't draw into textures of this format");
        }
        MTLTextureDescriptor* const texture_desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:to_metal(desc.format)
                                                               width:desc.width
                                                              height:desc.height
                                                           mipmapped:NO];
        texture_desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        texture_desc.storageMode = MTLStorageModePrivate;
        id<MTLTexture> texture = [m_device newTextureWithDescriptor:texture_desc];
        if (texture == nil) {
            return core::Error{core::ErrorCode::OutOfMemory, "Could not make a render target"};
        }
        return TextureResource{.texture = texture,
                               .format = desc.format,
                               .size = {desc.width, desc.height},
                               .render_target = true};
    }

    core::Result<void> resize_targets() {
        m_needs_resize = false;
        m_depth_target = nil;
        m_extent = {};
        if (m_requested_size.width == 0 || m_requested_size.height == 0) {
            return {};
        }
        m_layer.drawableSize = CGSizeMake(m_requested_size.width, m_requested_size.height);
        MTLTextureDescriptor* const depth =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:k_depth_format
                                                               width:m_requested_size.width
                                                              height:m_requested_size.height
                                                           mipmapped:NO];
        depth.usage = MTLTextureUsageRenderTarget;
        depth.storageMode = MTLStorageModePrivate;
        m_depth_target = [m_device newTextureWithDescriptor:depth];
        if (m_depth_target == nil) {
            return core::Error{core::ErrorCode::OutOfMemory, "Could not make the depth buffer"};
        }
        m_extent = m_requested_size;
        return {};
    }

    // Copies the frame about to be presented to memory the CPU reads once the GPU is done.
    id<MTLBuffer> copy_for_capture(id<MTLTexture> texture) {
        const NSUInteger row_bytes = texture.width * 4;
        id<MTLBuffer> buffer = [m_device newBufferWithLength:row_bytes * texture.height
                                                     options:MTLResourceStorageModeShared];
        if (buffer == nil) {
            DREAM_LOG_WARNING("Could not capture a frame: no memory to copy it to");
            return nil;
        }
        id<MTLBlitCommandEncoder> blit = [m_commands blitCommandEncoder];
        [blit copyFromTexture:texture
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(texture.width, texture.height, 1)
                            toBuffer:buffer
                   destinationOffset:0
              destinationBytesPerRow:row_bytes
            destinationBytesPerImage:row_bytes * texture.height];
        [blit endEncoding];
        return buffer;
    }

    // The window is BGRA, so blue and red swap places.
    void read_capture(id<MTLBuffer> buffer, platform::SurfaceSize size) {
        CapturedFrame frame{.width = size.width, .height = size.height};
        frame.pixels.resize(std::size_t{size.width} * size.height * 4);
        const auto* const in = static_cast<const std::byte*>(buffer.contents);
        for (std::size_t pixel = 0; pixel < std::size_t{size.width} * size.height; ++pixel) {
            frame.pixels[pixel * 4 + 0] = in[pixel * 4 + 2];
            frame.pixels[pixel * 4 + 1] = in[pixel * 4 + 1];
            frame.pixels[pixel * 4 + 2] = in[pixel * 4 + 0];
            frame.pixels[pixel * 4 + 3] = std::byte{255};
        }
        m_captured = std::move(frame);
    }

    // Runs on the command buffer's completion thread.
    void record_gpu_time(id<MTLCommandBuffer> done) {
        const double seconds = done.GPUEndTime - done.GPUStartTime;
        if (done.status != MTLCommandBufferStatusCompleted || seconds <= 0.0) {
            return;
        }
        const std::lock_guard lock(m_timing_mutex);
        if (m_gpu_frame_seconds.size() == k_kept_gpu_frame_times) {
            m_gpu_frame_seconds.pop_front();
        }
        m_gpu_frame_seconds.push_back(seconds);
    }

    // Objects still alive when the device closes were never destroyed, which over a long session
    // or repeated loads is a leak.
    void warn_about_leftovers() const {
        if (m_textures.size() + m_buffers.size() + m_shaders.size() + m_pipelines.size() > 0) {
            DREAM_LOG_WARNING("The graphics device closed with objects the game never destroyed: "
                              "{} textures, {} buffers, {} shaders and {} pipelines",
                              m_textures.size(), m_buffers.size(), m_shaders.size(),
                              m_pipelines.size());
        }
    }

    // Copies `data` into this frame's upload memory. Nothing only when memory runs out.
    std::optional<Uploaded> upload(std::span<const std::byte> data) {
        FrameMemory& frame = m_frames[m_frame_index];
        const std::size_t size = std::max<std::size_t>(data.size(), 1);
        DREAM_VERIFY(size <= k_upload_block_bytes, "An upload larger than a block");
        std::size_t offset = align_up(frame.upload_used, k_upload_alignment);
        if (frame.upload_block < frame.uploads.size() && offset + size > k_upload_block_bytes) {
            ++frame.upload_block;
            offset = 0;
        }
        if (frame.upload_block == frame.uploads.size()) {
            id<MTLBuffer> block = [m_device newBufferWithLength:k_upload_block_bytes
                                                        options:MTLResourceStorageModeShared];
            if (block == nil) {
                if (!m_frame_error.has_value()) {
                    m_frame_error = core::Error{core::ErrorCode::OutOfMemory,
                                                "Could not add per-frame upload memory"};
                }
                return std::nullopt;
            }
            frame.uploads.push_back(block);
            offset = 0;
        }
        id<MTLBuffer> buffer = frame.uploads[frame.upload_block];
        if (!data.empty()) {
            std::memcpy(static_cast<std::byte*>(buffer.contents) + offset, data.data(),
                        data.size());
        }
        frame.upload_used = offset + size;
        return Uploaded{.buffer = buffer, .offset = offset};
    }

    // Copies data into this frame's vertex memory, four-byte aligned. Returns the offset, or
    // nothing if it doesn't fit.
    std::optional<std::size_t> copy_to_frame(std::span<const std::byte> data) {
        FrameMemory& frame = m_frames[m_frame_index];
        const std::size_t offset = align_up(frame.geometry_used, 4);
        if (offset + data.size() > k_max_frame_vertex_bytes) {
            return std::nullopt;
        }
        if (!data.empty()) {
            std::memcpy(static_cast<std::byte*>(frame.geometry.contents) + offset, data.data(),
                        data.size());
        }
        frame.geometry_used = offset + data.size();
        return offset;
    }

    void end_encoders() {
        if (m_render != nil) {
            [m_render endEncoding];
            m_render = nil;
        }
    }

    // CommandList

    void begin_render_pass(const ClearColor& color) override {
        DREAM_VERIFY(m_in_frame && !m_in_pass, "Render pass started in the wrong place");
        @autoreleasepool {
            MTLRenderPassDescriptor* const pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = m_drawable.texture;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(color.r, color.g, color.b,
                                                                    color.a);
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.depthAttachment.texture = m_depth_target;
            pass.depthAttachment.loadAction = MTLLoadActionClear;
            pass.depthAttachment.clearDepth = 1.0;
            pass.depthAttachment.storeAction = MTLStoreActionDontCare;
            start_pass(pass, m_extent, std::nullopt, std::nullopt);
        }
    }

    void begin_render_pass(const RenderTargets& targets) override {
        DREAM_VERIFY(m_in_frame && !m_in_pass, "Render pass started in the wrong place");
        const TextureResource* const color =
            m_textures.get(handle_cast<TextureResource>(targets.color));
        const TextureResource* const depth =
            m_textures.get(handle_cast<TextureResource>(targets.depth));
        DREAM_VERIFY(color != nullptr || depth != nullptr, "A render pass needs a target");
        DREAM_VERIFY(color == nullptr || (color->render_target && !is_depth(color->format)),
                     "The color target must be a color render target");
        DREAM_VERIFY(depth == nullptr || (depth->render_target && is_depth(depth->format)),
                     "The depth target must be a depth render target");
        DREAM_VERIFY(color == nullptr || depth == nullptr || color->size == depth->size,
                     "A pass's targets must be the same size");
        @autoreleasepool {
            MTLRenderPassDescriptor* const pass = [MTLRenderPassDescriptor renderPassDescriptor];
            if (color != nullptr) {
                pass.colorAttachments[0].texture = color->texture;
                pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                if (targets.clear_color.has_value()) {
                    const ClearColor& value = *targets.clear_color;
                    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                    pass.colorAttachments[0].clearColor =
                        MTLClearColorMake(value.r, value.g, value.b, value.a);
                } else {
                    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
                }
            }
            if (depth != nullptr) {
                pass.depthAttachment.texture = depth->texture;
                pass.depthAttachment.storeAction = MTLStoreActionStore;
                if (targets.clear_depth.has_value()) {
                    pass.depthAttachment.loadAction = MTLLoadActionClear;
                    pass.depthAttachment.clearDepth = *targets.clear_depth;
                } else {
                    pass.depthAttachment.loadAction = MTLLoadActionLoad;
                }
            }
            start_pass(pass, color != nullptr ? color->size : depth->size,
                       color != nullptr ? std::optional(color->format) : std::nullopt,
                       depth != nullptr ? std::optional(depth->format) : std::nullopt);
            m_pass_textures = {color != nullptr ? color->texture : nil,
                               depth != nullptr ? depth->texture : nil};
        }
    }

    void start_pass(MTLRenderPassDescriptor* pass, platform::SurfaceSize size,
                    std::optional<TextureFormat> color, std::optional<TextureFormat> depth) {
        end_encoders();
        m_render = [m_commands renderCommandEncoderWithDescriptor:pass];
        m_in_pass = true;
        m_pass_size = size;
        m_pass_color = color;
        m_pass_depth = depth;
        m_pass_textures = {nil, nil};
        m_pipeline_bound = false;

        [m_render setViewport:MTLViewport{0.0, 0.0, static_cast<double>(size.width),
                                          static_cast<double>(size.height), 0.0, 1.0}];
        // The engine's front faces are counter-clockwise in its +Y-up clip space, as Metal's are.
        [m_render setFrontFacingWinding:MTLWindingCounterClockwise];
        set_scissor(std::nullopt);
        for (std::uint32_t slot = 0; slot < k_texture_slots; ++slot) {
            [m_render setVertexSamplerState:m_samplers[slot] atIndex:slot];
            [m_render setFragmentSamplerState:m_samplers[slot] atIndex:slot];
            bind_texture(slot, TextureHandle{});
        }
        m_bindings_dirty = true;
    }

    void end_render_pass() override {
        DREAM_VERIFY(m_in_pass, "No render pass to end");
        m_in_pass = false;
        end_encoders();
    }

    void bind_pipeline(PipelineHandle handle) override {
        const PipelineResource* const resource =
            m_pipelines.get(handle_cast<PipelineResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding a pipeline that doesn't exist");
        DREAM_VERIFY(resource->compute == nil,
                     "A compute pipeline is run with dispatch, not bound");
        DREAM_VERIFY(resource->color_target == m_pass_color &&
                         resource->depth_target == m_pass_depth,
                     "The pipeline was made for other render targets than this pass has");
        [m_render setRenderPipelineState:resource->state];
        [m_render setDepthStencilState:resource->depth];
        [m_render setCullMode:resource->cull];
        [m_render setDepthBias:resource->depth_bias
                    slopeScale:resource->slope_depth_bias
                         clamp:0.0f];
        m_pipeline_bound = true;
        m_primitive = resource->primitive;
        m_pipeline_instanced = resource->instanced;
    }

    void bind_vertex_buffer(BufferHandle handle) override {
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding a buffer that doesn't exist");
        m_vertex_buffer = Uploaded{.buffer = resource->buffer, .offset = 0};
        m_vertex_buffer_dirty = true;
    }

    void bind_index_buffer(BufferHandle handle, IndexFormat format) override {
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding a buffer that doesn't exist");
        m_index_buffer = Uploaded{.buffer = resource->buffer, .offset = 0};
        m_index_type = format == IndexFormat::UInt16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
    }

    void push_constants(std::span<const std::byte> data) override {
        DREAM_VERIFY(data.size() <= k_max_push_constant_size, "Too many push constants");
        m_push_constants = upload(data).value_or(Uploaded{});
        m_bindings_dirty = true;
    }

    void set_uniforms(std::span<const std::byte> data) override {
        DREAM_VERIFY(data.size() <= k_max_uniform_size, "Too many uniforms");
        m_uniforms = upload(data).value_or(Uploaded{});
        m_bindings_dirty = true;
    }

    void set_draw_uniforms(std::span<const std::byte> data) override {
        DREAM_VERIFY(data.size() <= k_max_draw_uniform_size, "Too many per-draw uniforms");
        m_draw_uniforms = upload(data).value_or(Uploaded{});
        m_bindings_dirty = true;
    }

    void bind_storage_buffer(std::uint32_t slot, BufferHandle handle) override {
        DREAM_VERIFY(slot < k_storage_slots, "There is no such storage slot");
        if (handle.is_valid()) {
            const BufferResource* const resource =
                m_buffers.get(handle_cast<BufferResource>(handle));
            DREAM_VERIFY(resource != nullptr && resource->storage,
                         "Binding a storage buffer that doesn't exist");
        }
        m_storage[slot] = handle;
        m_bindings_dirty = true;
    }

    // The storage buffer bound at `slot`, or an empty one.
    id<MTLBuffer> bound_storage(std::uint32_t slot) const {
        const BufferResource* const buffer =
            m_storage[slot].is_valid() ? m_buffers.get(handle_cast<BufferResource>(m_storage[slot]))
                                       : nullptr;
        return buffer != nullptr ? buffer->buffer : m_empty_storage;
    }

    // Sets the blocks and storage buffers for the next draw, on both stages.
    void flush_draw_bindings() {
        if (m_vertex_buffer_dirty && m_vertex_buffer.buffer != nil) {
            [m_render setVertexBuffer:m_vertex_buffer.buffer
                               offset:m_vertex_buffer.offset
                              atIndex:k_vertex_index];
            m_vertex_buffer_dirty = false;
        }
        if (!m_bindings_dirty) {
            return;
        }
        m_bindings_dirty = false;
        const auto set_block = [&](const Uploaded& block, NSUInteger index) {
            if (block.buffer == nil) {
                return;
            }
            [m_render setVertexBuffer:block.buffer offset:block.offset atIndex:index];
            [m_render setFragmentBuffer:block.buffer offset:block.offset atIndex:index];
        };
        set_block(m_uniforms, k_uniform_index);
        set_block(m_push_constants, k_push_constant_index);
        set_block(m_draw_uniforms, k_draw_uniform_index);
        for (std::uint32_t slot = 0; slot < k_storage_slots; ++slot) {
            set_block(Uploaded{.buffer = bound_storage(slot)}, k_storage_index + slot);
        }
    }

    void dispatch(PipelineHandle handle, std::array<std::uint32_t, 3> groups) override {
        DREAM_VERIFY(m_in_frame && !m_in_pass, "Dispatching outside a frame or inside a pass");
        const PipelineResource* const resource =
            m_pipelines.get(handle_cast<PipelineResource>(handle));
        DREAM_VERIFY(resource != nullptr && resource->compute != nil,
                     "Dispatching a pipeline that isn't a compute pipeline");
        @autoreleasepool {
            // Each dispatch has its own encoder, so Metal makes later dispatches and draws wait for
            // what it writes (ADR 0064).
            id<MTLComputeCommandEncoder> compute = [m_commands computeCommandEncoder];
            [compute setComputePipelineState:resource->compute];
            if (m_uniforms.buffer != nil) {
                [compute setBuffer:m_uniforms.buffer
                            offset:m_uniforms.offset
                           atIndex:k_uniform_index];
            }
            for (std::uint32_t slot = 0; slot < k_storage_slots; ++slot) {
                [compute setBuffer:bound_storage(slot) offset:0 atIndex:k_storage_index + slot];
            }
            [compute dispatchThreadgroups:MTLSizeMake(groups[0], groups[1], groups[2])
                    threadsPerThreadgroup:resource->threads];
            [compute endEncoding];
        }
    }

    void update_texture(TextureHandle handle, std::uint32_t first_row,
                        std::span<const std::byte> rows) override {
        DREAM_VERIFY(m_in_frame && !m_in_pass, "update_texture goes between render passes");
        const TextureResource* const texture = m_textures.get(handle_cast<TextureResource>(handle));
        DREAM_VERIFY(texture != nullptr && texture->dynamic,
                     "Updating a texture that isn't dynamic");
        const std::size_t row_bytes = texture_level_bytes(texture->format, texture->size.width, 1);
        const std::size_t row_count = rows.size() / row_bytes;
        DREAM_VERIFY(row_count * row_bytes == rows.size() &&
                         first_row + row_count <= texture->size.height,
                     "update_texture takes whole rows within the texture");
        if (row_count == 0) {
            return;
        }
        @autoreleasepool {
            // Copied by the GPU, so draws before it read the old rows and later ones the new.
            const std::optional<Uploaded> staged = upload(rows);
            if (!staged.has_value()) {
                return;
            }
            id<MTLBlitCommandEncoder> blit = [m_commands blitCommandEncoder];
            [blit copyFromBuffer:staged->buffer
                       sourceOffset:staged->offset
                  sourceBytesPerRow:row_bytes
                sourceBytesPerImage:row_bytes * row_count
                         sourceSize:MTLSizeMake(texture->size.width, row_count, 1)
                          toTexture:texture->texture
                   destinationSlice:0
                   destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, first_row, 0)];
            [blit endEncoding];
        }
    }

    bool update_buffer(BufferHandle handle, std::span<const std::byte> contents) override {
        DREAM_VERIFY(m_in_frame && !m_in_pass, "update_buffer goes between render passes");
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr && resource->dynamic &&
                         resource->buffer.length == contents.size(),
                     "update_buffer replaces all of a dynamic buffer");
        @autoreleasepool {
            // Copied by the GPU, so draws before it read the old vertices and later ones the new.
            const std::optional<std::size_t> offset = copy_to_frame(contents);
            if (!offset.has_value()) {
                return false;
            }
            id<MTLBlitCommandEncoder> blit = [m_commands blitCommandEncoder];
            [blit copyFromBuffer:m_frames[m_frame_index].geometry
                     sourceOffset:*offset
                         toBuffer:resource->buffer
                destinationOffset:0
                             size:contents.size()];
            [blit endEncoding];
        }
        return true;
    }

    void bind_texture(std::uint32_t slot, TextureHandle handle) override {
        DREAM_VERIFY(m_in_pass, "Binding a texture outside a render pass");
        DREAM_VERIFY(slot < k_texture_slots, "There is no such texture slot");
        id<MTLTexture> texture =
            slot == k_shadow_slot ? m_far_depth_texture.texture : m_white_texture.texture;
        if (handle.is_valid()) {
            const TextureResource* const resource =
                m_textures.get(handle_cast<TextureResource>(handle));
            DREAM_VERIFY(resource != nullptr, "Binding a texture that doesn't exist");
            DREAM_VERIFY(slot_takes(slot, is_depth(resource->format)),
                         "Only the shadow slot and the depth read slot take depth textures, and "
                         "the shadow slot only those");
            DREAM_VERIFY(resource->texture != m_pass_textures[0] &&
                             resource->texture != m_pass_textures[1],
                         "A pass can't read the textures it draws into");
            texture = resource->texture;
        }
        [m_render setVertexTexture:texture atIndex:texture_register(slot)];
        [m_render setFragmentTexture:texture atIndex:texture_register(slot)];
    }

    void draw_indexed(std::uint32_t index_count) override {
        draw_indexed_range(0, index_count);
    }

    void draw_indexed_range(std::uint32_t first_index, std::uint32_t index_count) override {
        DREAM_VERIFY(m_in_pass && m_pipeline_bound, "Drawing without a pass and pipeline");
        DREAM_VERIFY(m_index_buffer.buffer != nil, "Drawing without an index buffer");
        if (index_count == 0) {
            return;
        }
        flush_draw_bindings();
        const std::size_t index_bytes = m_index_type == MTLIndexTypeUInt16 ? 2 : 4;
        [m_render drawIndexedPrimitives:m_primitive
                             indexCount:index_count
                              indexType:m_index_type
                            indexBuffer:m_index_buffer.buffer
                      indexBufferOffset:m_index_buffer.offset + first_index * index_bytes];
    }

    bool draw_vertices(std::span<const std::byte> vertices, std::uint32_t vertex_count) override {
        DREAM_VERIFY(m_in_pass && m_pipeline_bound, "Drawing without a pass and pipeline");
        DREAM_VERIFY(vertex_count == 0 || vertices.size() % vertex_count == 0,
                     "The vertex data doesn't divide into vertex_count vertices");
        if (vertex_count == 0) {
            return true;
        }
        const std::optional<std::size_t> offset = copy_to_frame(vertices);
        if (!offset.has_value()) {
            return false;
        }
        m_vertex_buffer = Uploaded{.buffer = m_frames[m_frame_index].geometry, .offset = *offset};
        m_vertex_buffer_dirty = true;
        flush_draw_bindings();
        [m_render drawPrimitives:m_primitive vertexStart:0 vertexCount:vertex_count];
        return true;
    }

    bool bind_frame_geometry(std::span<const std::byte> vertices,
                             std::span<const std::uint32_t> indices) override {
        DREAM_VERIFY(m_in_pass, "Binding geometry outside a render pass");
        FrameMemory& frame = m_frames[m_frame_index];
        const std::size_t start = frame.geometry_used;
        const std::optional<std::size_t> vertex_offset = copy_to_frame(vertices);
        const std::optional<std::size_t> index_offset =
            vertex_offset.has_value() ? copy_to_frame(std::as_bytes(indices)) : std::nullopt;
        if (!index_offset.has_value()) {
            frame.geometry_used = start;
            return false;
        }
        m_vertex_buffer = Uploaded{.buffer = frame.geometry, .offset = *vertex_offset};
        m_vertex_buffer_dirty = true;
        m_index_buffer = Uploaded{.buffer = frame.geometry, .offset = *index_offset};
        m_index_type = MTLIndexTypeUInt32;
        return true;
    }

    bool bind_instances(std::span<const std::byte> instances) override {
        DREAM_VERIFY(m_in_pass, "Binding instances outside a render pass");
        const std::optional<std::size_t> offset = copy_to_frame(instances);
        if (!offset.has_value()) {
            return false;
        }
        m_instance_buffer = Uploaded{.buffer = m_frames[m_frame_index].geometry, .offset = *offset};
        return true;
    }

    // Metal reads any buffer as vertices, so a storage buffer is bound as it is, with no copy.
    void bind_instance_buffer(BufferHandle handle, std::uint64_t offset) override {
        DREAM_VERIFY(m_in_pass, "Binding instances outside a render pass");
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr && resource->storage,
                     "Binding instances from a buffer that isn't a storage buffer");
        DREAM_VERIFY(offset % k_storage_element_size == 0,
                     "Instances start at a multiple of 16 bytes");
        m_instance_buffer = Uploaded{.buffer = resource->buffer,
                                     .offset = static_cast<std::size_t>(offset)};
    }

    void draw_indexed_instanced(std::uint32_t first_index, std::uint32_t index_count,
                                std::uint32_t instance_count) override {
        if (index_count == 0 || instance_count == 0) {
            return;
        }
        flush_instances();
        const std::size_t index_bytes = m_index_type == MTLIndexTypeUInt16 ? 2 : 4;
        [m_render drawIndexedPrimitives:m_primitive
                             indexCount:index_count
                              indexType:m_index_type
                            indexBuffer:m_index_buffer.buffer
                      indexBufferOffset:m_index_buffer.offset + first_index * index_bytes
                          instanceCount:instance_count];
    }

    void draw_indexed_indirect(BufferHandle arguments, std::uint64_t offset) override {
        const BufferResource* const resource =
            m_buffers.get(handle_cast<BufferResource>(arguments));
        DREAM_VERIFY(resource != nullptr && resource->storage,
                     "Drawing what a buffer that isn't a storage buffer says");
        DREAM_VERIFY(offset % k_storage_element_size == 0,
                     "What to draw starts at a multiple of 16 bytes");
        flush_instances();
        [m_render drawIndexedPrimitives:m_primitive
                              indexType:m_index_type
                            indexBuffer:m_index_buffer.buffer
                      indexBufferOffset:m_index_buffer.offset
                         indirectBuffer:resource->buffer
                   indirectBufferOffset:static_cast<NSUInteger>(offset)];
    }

    // Binds what an instanced draw reads.
    void flush_instances() {
        DREAM_VERIFY(m_in_pass && m_pipeline_bound, "Drawing without a pass and pipeline");
        DREAM_VERIFY(m_index_buffer.buffer != nil, "Drawing without an index buffer");
        flush_draw_bindings();
        // A pipeline with no instance attributes reads none (ADR 0066).
        if (m_pipeline_instanced && m_instance_buffer.buffer != nil) {
            [m_render setVertexBuffer:m_instance_buffer.buffer
                               offset:m_instance_buffer.offset
                              atIndex:k_instance_index];
        }
    }

    void set_scissor(std::optional<ScissorRect> rect) override {
        DREAM_VERIFY(m_in_pass, "Setting a scissor outside a render pass");
        const auto width = static_cast<std::int64_t>(m_pass_size.width);
        const auto height = static_cast<std::int64_t>(m_pass_size.height);
        std::int64_t left = 0;
        std::int64_t top = 0;
        std::int64_t right = width;
        std::int64_t bottom = height;
        if (rect.has_value()) {
            // Clamped to the target, which Metal requires.
            left = std::clamp<std::int64_t>(rect->x, 0, width);
            top = std::clamp<std::int64_t>(rect->y, 0, height);
            right = std::clamp<std::int64_t>(std::int64_t{rect->x} + rect->width, left, width);
            bottom = std::clamp<std::int64_t>(std::int64_t{rect->y} + rect->height, top, height);
        }
        [m_render setScissorRect:MTLScissorRect{static_cast<NSUInteger>(left),
                                                static_cast<NSUInteger>(top),
                                                static_cast<NSUInteger>(right - left),
                                                static_cast<NSUInteger>(bottom - top)}];
    }

    id<MTLDevice> m_device;
    std::string m_gpu_name;
    id<MTLCommandQueue> m_queue;
    std::array<id<MTLSamplerState>, k_texture_slots> m_samplers;
    id<MTLBuffer> m_empty_storage;
    TextureResource m_white_texture;
    TextureResource m_far_depth_texture;

    CAMetalLayer* m_layer = nil;
#if TARGET_OS_OSX
    // Kept for a layer attached later, such as after the app comes back.
    bool m_vsync = true;
#endif
    id<MTLTexture> m_depth_target;
    platform::SurfaceSize m_extent;
    platform::SurfaceSize m_requested_size;
    bool m_was_attached = false;
    bool m_needs_resize = false;

    // Counts the frames the GPU hasn't finished, so their memory isn't written again too early.
    dispatch_semaphore_t m_frames_free = nil;
    std::array<FrameMemory, k_frames_in_flight> m_frames;
    std::size_t m_frame_index = 0;
    id<CAMetalDrawable> m_drawable;
    id<MTLCommandBuffer> m_commands;
    id<MTLRenderCommandEncoder> m_render;
    std::optional<core::Error> m_frame_error;

    bool m_capture_requested = false;
    std::optional<CapturedFrame> m_captured;

    bool m_in_frame = false;
    bool m_in_pass = false;
    platform::SurfaceSize m_pass_size;
    std::optional<TextureFormat> m_pass_color;
    std::optional<TextureFormat> m_pass_depth;
    std::array<id<MTLTexture>, 2> m_pass_textures;
    // What draws need of the bound pipeline. Copied, as making another may move them all.
    bool m_pipeline_bound = false;
    MTLPrimitiveType m_primitive = MTLPrimitiveTypeTriangle;
    bool m_pipeline_instanced = false;

    Uploaded m_vertex_buffer;
    bool m_vertex_buffer_dirty = true;
    Uploaded m_instance_buffer;
    Uploaded m_index_buffer;
    MTLIndexType m_index_type = MTLIndexTypeUInt16;
    Uploaded m_uniforms;
    Uploaded m_push_constants;
    Uploaded m_draw_uniforms;
    bool m_bindings_dirty = true;
    std::array<BufferHandle, k_storage_slots> m_storage{};

    core::HandlePool<TextureResource> m_textures;
    core::HandlePool<BufferResource> m_buffers;
    core::HandlePool<ShaderResource> m_shaders;
    core::HandlePool<PipelineResource> m_pipelines;

    std::mutex m_timing_mutex;
    std::deque<double> m_gpu_frame_seconds;
};

core::Result<std::unique_ptr<Device>> create(const core::Config& config) {
    auto device = std::make_unique<MetalDevice>();
    if (core::Result<void> result = device->initialize(config); !result.has_value()) {
        return result.error();
    }
    return std::unique_ptr<Device>{std::move(device)};
}

} // namespace

[[nodiscard]] core::Result<void> register_rhi_metal(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Device>{.name = "metal", .create = &create});
}

} // namespace dream::modules
