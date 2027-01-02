#include "dream/core/assert.h"
#include "dream/core/handle.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/core/profile.h"
#include "dream/rhi/rhi.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

// volk loads Vulkan at run time, so the program starts on machines without a Vulkan driver and can
// fall back to another backend. On iOS, where MoltenVK is linked into the program, volk's function
// pointers live in a namespace, as MoltenVK's functions have their names (ADR 0088).
#if defined(__APPLE__) && TARGET_OS_IPHONE
#define VOLK_NAMESPACE
#endif
#define VOLK_IMPLEMENTATION
#include <volk.h>

#if defined(__APPLE__) && TARGET_OS_IPHONE
using namespace volk;

// MoltenVK's own entry point, which gives every other function, as a loader's would.
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance,
                                                                              const char* name);
#endif

#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>

#include <cstdlib>
#include <cstring>
#endif

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace dream::modules {
namespace {

using namespace rhi;

constexpr std::uint32_t k_frames_in_flight = 2;

// How many measured frames are kept for take_gpu_frame_seconds before the oldest are dropped.
constexpr std::size_t k_kept_gpu_frame_times = 16;

// How much uniform data, and how many different texture bindings, one frame can use.
// Each frame's uniforms and per-draw uniforms (ADR 0036) share this buffer.
constexpr VkDeviceSize k_uniform_buffer_size = 4 * 1024 * 1024;
constexpr std::uint32_t k_max_descriptor_sets_per_frame = 512;
// What a buffer that ray meshes are built from is also made for (ADR 0200).
constexpr VkBufferUsageFlags k_ray_input_usage =
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
// The most textures that one frame's ray scene has, the white one included (ADR 0202). Those after
// them read as white.
constexpr std::uint32_t k_most_ray_textures = 4096;
constexpr const char* k_validation_layer = "VK_LAYER_KHRONOS_validation";
// VK_KHR_portability_subset, a provisional extension whose name the headers give only to programs
// that turn on beta extensions.
constexpr std::string_view k_portability_subset = "VK_KHR_portability_subset";

#if defined(NDEBUG)
constexpr bool k_validation_by_default = false;
#else
constexpr bool k_validation_by_default = true;
#endif

core::Error vulkan_error(std::string_view action, VkResult result) {
    return core::Error{core::ErrorCode::Unknown,
                       std::format("{} failed with Vulkan error {}", action,
                                   static_cast<int>(result))};
}

// Whether SPIR-V declares a storage buffer: a pointer into the StorageBuffer storage class, or a
// block decorated BufferBlock, as SPIR-V 1.3 and earlier write them. Malformed code says no; Vulkan
// refuses it anyway.
bool declares_storage(std::span<const std::uint32_t> words) {
    constexpr std::uint32_t op_decorate = 71;
    constexpr std::uint32_t op_type_pointer = 32;
    constexpr std::uint32_t buffer_block = 3;
    constexpr std::uint32_t storage_buffer = 12;
    for (std::size_t at = 5; at < words.size();) {
        const std::uint32_t count = words[at] >> 16;
        const std::uint32_t opcode = words[at] & 0xffffu;
        if (count == 0 || at + count > words.size()) {
            return false;
        }
        if ((opcode == op_decorate && count >= 3 && words[at + 2] == buffer_block) ||
            (opcode == op_type_pointer && count >= 4 && words[at + 2] == storage_buffer)) {
            return true;
        }
        at += count;
    }
    return false;
}

core::Error invalid(std::string_view message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::string(message)};
}

VKAPI_ATTR VkBool32 VKAPI_CALL on_validation_message(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT /*types*/,
    const VkDebugUtilsMessengerCallbackDataEXT* data, void* /*user_data*/) {
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        DREAM_LOG_ERROR("Vulkan: {}", data->pMessage);
    } else {
        DREAM_LOG_WARNING("Vulkan: {}", data->pMessage);
    }
    return VK_FALSE;
}

struct BufferResource {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    // How much update_buffer replaces, or 0 for one that stays as it was made (ADR 0198).
    std::size_t dynamic_size = 0;
    BufferUsage usage = BufferUsage::Vertex;
    std::size_t size = 0;
};

// What rays hit: an acceleration structure, in a buffer of its own (ADR 0200).
struct RayStructure {
    VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
};

struct RayMeshResource {
    // How to build it, until it is.
    RayMeshDesc desc;
    RayStructure built;
    bool ready = false;
    // For one that changes, the frame it was last built in, counted from 1.
    std::uint64_t built_in = 0;
};

// Memory on the graphics card that it also finds by an address, and `mapped` where the program
// writes it.
struct AddressedBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    std::byte* mapped = nullptr;
};

// What shaders read about what a ray hits, as rhi.h lays it out (ADR 0202).
struct RaySurface {
    VkDeviceAddress vertices = 0;
    VkDeviceAddress indices = 0;
    std::array<std::uint32_t, 4> textures{};
    std::uint32_t stride = 0;
    std::array<std::uint32_t, 3> unused{};
    std::array<float, 12> values{};
};
static_assert(sizeof(RaySurface) == 96);

struct ShaderResource {
    VkShaderModule module = VK_NULL_HANDLE;
    // A fragment shader that declares a storage buffer (ADR 0079).
    bool reads_storage = false;
};

struct PipelineResource {
    VkPipeline pipeline = VK_NULL_HANDLE;
    // A compute pipeline, for dispatch, not drawing (ADR 0064).
    bool compute = false;
    // Its fragment shader reads storage buffers, which a later dispatch may write (ADR 0079).
    bool fragment_reads_storage = false;
    std::optional<TextureFormat> color_target;
    std::optional<TextureFormat> depth_target;
};

struct TextureResource {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    TextureFormat format = TextureFormat::Rgba8Srgb;
    VkExtent2D extent{};
    bool render_target = false;
    // Its rows can be replaced with update_texture (ADR 0037).
    bool dynamic = false;
};

// A render pass for passes into textures, by the targets' formats and whether each is cleared.
// Pipelines are made with the one that clears, which any of the same formats is compatible with.
struct TargetPassKey {
    VkFormat color = VK_FORMAT_UNDEFINED;
    VkFormat depth = VK_FORMAT_UNDEFINED;
    bool clear_color = true;
    bool clear_depth = true;
    auto operator<=>(const TargetPassKey&) const = default;
};

// A framebuffer for one pair of render targets, made the first time a pass uses them.
struct TargetFramebuffer {
    VkImageView color = VK_NULL_HANDLE;
    VkImageView depth = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
};

// The textures of every slot, by handle, which picks the descriptor set a draw uses.
// What a descriptor set holds: the texture in each slot, then the storage buffer in each storage
// slot (ADR 0064).
// The last is the scene that rays go through, by a number of its own, or 0 (ADR 0200).
using TextureSlotsKey = std::array<std::uint64_t, k_texture_slots + k_storage_slots + 1>;

struct FrameResources {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkFence in_flight = VK_NULL_HANDLE;
    VkSemaphore image_available = VK_NULL_HANDLE;
    // The same for the frame's second picture (ADR 0204), where the device may show those.
    VkSemaphore second_available = VK_NULL_HANDLE;
    // The last of the frames handed to the presenter from this slot, as m_handed counts them.
    std::uint64_t handed = 0;
    // Whether the last submission from this slot wrote its GPU timestamps, for reading once its
    // fence has signaled.
    bool timestamps_written = false;
    // The last submission from this slot, as m_submissions counts them.
    std::uint64_t submission = 0;

    // Uniform data is appended here during the frame, and each draw selects its part by offset.
    VkBuffer uniform_buffer = VK_NULL_HANDLE;
    VmaAllocation uniform_allocation = VK_NULL_HANDLE;
    std::byte* uniform_memory = nullptr;
    VkDeviceSize uniform_used = 0;

    // The same for CommandList::draw_vertices.
    VkBuffer vertex_buffer = VK_NULL_HANDLE;
    VmaAllocation vertex_allocation = VK_NULL_HANDLE;
    std::byte* vertex_memory = nullptr;
    VkDeviceSize vertex_used = 0;

    // One descriptor set per combination of textures used this frame. The map keeps its entries
    // from frame to frame, so it allocates nothing once warm; an entry counts only if it was made
    // since the pool was last reset, which `pool_resets` tells.
    struct CachedSet {
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::uint64_t made_after_reset = 0;
    };
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
    std::map<TextureSlotsKey, CachedSet> descriptor_sets;
    std::uint64_t pool_resets = 0;

    // The frame's ray scene (ADR 0200), with room for `ray_room` instances, which are written to
    // `ray_instances`, and `ray_scene_key` telling it from those before it.
    RayStructure ray_scene;
    AddressedBuffer ray_instances;
    AddressedBuffer ray_scratch;
    AddressedBuffer ray_surfaces;
    VkDescriptorSet ray_set = VK_NULL_HANDLE;
    // The textures in `ray_set`, by handle.
    std::vector<std::uint64_t> ray_textures;
    std::uint32_t ray_room = 0;
    std::uint64_t ray_scene_key = 0;
};

// A frame's pictures, for the presenter to show (ADR 0204).
struct HandedFrame {
    // Signaled when the frame is drawn.
    VkFence drawn = VK_NULL_HANDLE;
    std::uint32_t count = 1;
    std::array<std::uint32_t, 2> images{};
    std::array<VkSemaphore, 2> ready{};
};

struct StagingBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
};

// Objects the GPU may still use, destroyed once it has finished the submission `submission`.
struct Retired {
    std::uint64_t submission = 0;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    // The buffer's or the image's.
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    // Destroyed before the buffer it is in.
    VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
    // An upload's, and how much staging memory it holds.
    VkCommandBuffer upload = VK_NULL_HANDLE;
    VkDeviceSize staging_bytes = 0;
};

// Uploads run beside the frames, and their staging memory waits for the GPU. Past this much, as
// while a game starts, the next upload waits for it.
constexpr VkDeviceSize k_most_staging_bytes = 64 * 1024 * 1024;

VkFormat to_vulkan(TextureFormat format) {
    switch (format) {
    case TextureFormat::Rgba8Srgb:
        return VK_FORMAT_R8G8B8A8_SRGB;
    case TextureFormat::Rgba8Unorm:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case TextureFormat::Bc7Srgb:
        return VK_FORMAT_BC7_SRGB_BLOCK;
    case TextureFormat::Bc7Unorm:
        return VK_FORMAT_BC7_UNORM_BLOCK;
    case TextureFormat::Astc4x4Srgb:
        return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    case TextureFormat::Astc4x4Unorm:
        return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case TextureFormat::Rgba16Float:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TextureFormat::Rg11B10Float:
        return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case TextureFormat::Depth32Float:
        return VK_FORMAT_D32_SFLOAT;
    case TextureFormat::Rgba32Float:
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
    return VK_FORMAT_UNDEFINED;
}

VkFormat to_vulkan(VertexFormat format) {
    switch (format) {
    case VertexFormat::Float2:
        return VK_FORMAT_R32G32_SFLOAT;
    case VertexFormat::Float3:
        return VK_FORMAT_R32G32B32_SFLOAT;
    case VertexFormat::Float4:
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    case VertexFormat::UByte4Norm:
        return VK_FORMAT_R8G8B8A8_UNORM;
    }
    return VK_FORMAT_UNDEFINED;
}

class VulkanDevice final : public Device, private CommandList {
public:
    VulkanDevice() = default;
    VulkanDevice(const VulkanDevice&) = delete;
    VulkanDevice& operator=(const VulkanDevice&) = delete;

    ~VulkanDevice() override {
        warn_about_leftovers();
        if (m_device != VK_NULL_HANDLE) {
            wait_idle();
            stop_presenter();
            // Whatever the game left is freed here, so the allocator and device close cleanly.
            m_pipelines.for_each([this](core::Handle<PipelineResource> /*handle*/,
                                        const PipelineResource& pipeline) {
                vkDestroyPipeline(m_device, pipeline.pipeline, nullptr);
            });
            m_shaders.for_each(
                [this](core::Handle<ShaderResource> /*handle*/, const ShaderResource& shader) {
                    vkDestroyShaderModule(m_device, shader.module, nullptr);
                });
            m_textures.for_each(
                [this](core::Handle<TextureResource> /*handle*/, const TextureResource& texture) {
                    destroy_texture_resource(texture);
                });
            m_buffers.for_each(
                [this](core::Handle<BufferResource> /*handle*/, const BufferResource& buffer) {
                    vmaDestroyBuffer(m_allocator, buffer.buffer, buffer.allocation);
                });
            m_ray_meshes.for_each(
                [this](core::Handle<RayMeshResource> /*handle*/, const RayMeshResource& mesh) {
                    destroy_ray_structure(mesh.built);
                });
            detach_surface();
            for (FrameResources& frame : m_frames) {
                destroy_ray_structure(frame.ray_scene);
                for (const AddressedBuffer& memory :
                     {frame.ray_instances, frame.ray_scratch, frame.ray_surfaces}) {
                    if (memory.buffer != VK_NULL_HANDLE) {
                        vmaDestroyBuffer(m_allocator, memory.buffer, memory.allocation);
                    }
                }
                vkDestroyCommandPool(m_device, frame.pool, nullptr);
                vkDestroyFence(m_device, frame.in_flight, nullptr);
                vkDestroySemaphore(m_device, frame.image_available, nullptr);
                vkDestroySemaphore(m_device, frame.second_available, nullptr);
                vkDestroyDescriptorPool(m_device, frame.descriptor_pool, nullptr);
                if (frame.uniform_buffer != VK_NULL_HANDLE) {
                    vmaDestroyBuffer(m_allocator, frame.uniform_buffer, frame.uniform_allocation);
                }
                if (frame.vertex_buffer != VK_NULL_HANDLE) {
                    vmaDestroyBuffer(m_allocator, frame.vertex_buffer, frame.vertex_allocation);
                }
            }
            destroy_texture_resource(m_white_texture);
            destroy_texture_resource(m_far_depth_texture);
            if (m_placeholder_storage.buffer != VK_NULL_HANDLE) {
                vmaDestroyBuffer(m_allocator, m_placeholder_storage.buffer,
                                 m_placeholder_storage.allocation);
            }
            for (const TargetFramebuffer& target : m_target_framebuffers) {
                vkDestroyFramebuffer(m_device, target.framebuffer, nullptr);
            }
            for (const auto& [key, pass] : m_target_passes) {
                vkDestroyRenderPass(m_device, pass, nullptr);
            }
            vkDestroyQueryPool(m_device, m_timestamps, nullptr);
            vkDestroyCommandPool(m_device, m_upload_pool, nullptr);
            for (const VkSampler sampler : m_samplers) {
                vkDestroySampler(m_device, sampler, nullptr);
            }
            vkDestroySampler(m_device, m_depth_read_sampler, nullptr);
            vkDestroyRenderPass(m_device, m_render_pass, nullptr);
            vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
            vkDestroyDescriptorSetLayout(m_device, m_descriptor_layout, nullptr);
            if (m_ray_layout != VK_NULL_HANDLE) {
                vkDestroyDescriptorPool(m_device, m_ray_pool, nullptr);
                vkDestroyDescriptorSetLayout(m_device, m_ray_layout, nullptr);
            }
            vmaDestroyAllocator(m_allocator);
            vkDestroyPipelineCache(m_device, m_pipeline_cache, nullptr);
            vkDestroyDevice(m_device, nullptr);
        }
        if (m_instance != VK_NULL_HANDLE) {
            if (m_messenger != VK_NULL_HANDLE) {
                vkDestroyDebugUtilsMessengerEXT(m_instance, m_messenger, nullptr);
            }
            vkDestroyInstance(m_instance, nullptr);
        }
    }

    [[nodiscard]] core::Result<void> initialize(const core::Config& config) {
        if (!load_packaged_loader()) {
            if (const VkResult result = volkInitialize(); result != VK_SUCCESS) {
                return vulkan_error("Loading the Vulkan driver", result);
            }
        }
        if (auto result = create_instance(config); !result.has_value()) {
            return result;
        }
        m_wants_rays = config.get_bool("rhi.ray_tracing").value_or(false);
        m_wants_pairs = config.get_bool("rhi.frame_pairs").value_or(false);
        if (auto result = choose_physical_device(); !result.has_value()) {
            return result;
        }
        if (auto result = create_device(); !result.has_value()) {
            return result;
        }
        if (auto result = create_frame_resources(); !result.has_value()) {
            return result;
        }

        constexpr std::array k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255},
                                           std::byte{255}};
        core::Result<TextureResource> white = upload_texture(
            TextureDesc{.width = 1, .height = 1, .generate_mipmaps = false}, k_white_pixel);
        if (!white.has_value()) {
            return white.error();
        }
        m_white_texture = white.value();

        // What an unbound storage slot holds, so every descriptor is valid (ADR 0064).
        const std::array<std::byte, k_storage_element_size> zeros{};
        core::Result<BufferHandle> placeholder = create_buffer(BufferUsage::Storage, zeros);
        if (!placeholder.has_value()) {
            return placeholder.error();
        }
        // The device's own, not the game's: out of the pool, so it isn't counted as left over.
        const auto placeholder_key = handle_cast<BufferResource>(placeholder.value());
        m_placeholder_storage = *m_buffers.get(placeholder_key);
        m_buffers.destroy(placeholder_key);

        // The shadow slot's default: a depth at the far plane, so every comparison passes.
        core::Result<TextureResource> far_depth = create_render_target(
            TextureDesc{.width = 1, .height = 1, .format = TextureFormat::Depth32Float,
                        .render_target = true},
            1.0f);
        if (!far_depth.has_value()) {
            return far_depth.error();
        }
        m_far_depth_texture = far_depth.value();
        return {};
    }

    core::Result<void> attach_surface(const platform::NativeWindow& window,
                                      platform::SurfaceSize size) override {
        detach_surface();

        if (auto result = create_surface(window); !result.has_value()) {
            return result;
        }

        VkBool32 can_present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(m_physical_device, m_queue_family, m_surface,
                                             &can_present);
        if (can_present != VK_TRUE) {
            detach_surface();
            return core::Error{core::ErrorCode::Unknown, "This GPU can't draw to this window"};
        }
        if (m_present_queue != VK_NULL_HANDLE) {
            VkBool32 can_show = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(m_physical_device, m_present_family, m_surface,
                                                 &can_show);
            VkSurfaceCapabilitiesKHR capabilities{};
            const bool known = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
                                   m_physical_device, m_surface, &capabilities) == VK_SUCCESS;
            m_surface_takes_pairs =
                can_show == VK_TRUE && (!known || capabilities.maxImageCount == 0 ||
                                        capabilities.maxImageCount >= pair_images(capabilities));
            if (!m_surface_takes_pairs) {
                DREAM_LOG_INFO("This window can't show a picture while another is drawn, so none "
                               "are shown between frames");
            }
        }

        m_requested_size = size;
        m_surface_lost = false;
        m_needs_new_swapchain = false;
        if (auto result = create_swapchain(); !result.has_value()) {
            detach_surface();
            return result;
        }
        return {};
    }

    void detach_surface() override {
        if (m_surface == VK_NULL_HANDLE) {
            return;
        }
        wait_idle();
        destroy_swapchain_targets();
        vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
        m_swapchain = VK_NULL_HANDLE;
        vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
        m_surface = VK_NULL_HANDLE;
    }

    bool set_vsync(bool enabled) override {
        if (enabled != m_vsync) {
            m_vsync = enabled;
            m_needs_new_swapchain = true;
        }
        return enabled || unsynced_present_mode() != VK_PRESENT_MODE_FIFO_KHR;
    }

    bool supports_frame_pairs() const override {
        return m_present_queue != VK_NULL_HANDLE && m_surface_takes_pairs;
    }

    void use_frame_pairs(bool enabled) override {
        m_pairs_asked = enabled;
    }

    void resize_surface(platform::SurfaceSize size) override {
        if (size != m_requested_size) {
            m_requested_size = size;
            m_needs_new_swapchain = true;
        }
    }

    std::string_view gpu_name() const override {
        return m_gpu_name;
    }

    DeviceFeatures features() const override {
        return m_features;
    }

    bool use_pipeline_cache(std::span<const std::byte> saved) override {
        vkDestroyPipelineCache(m_device, m_pipeline_cache, nullptr);
        m_pipeline_cache = VK_NULL_HANDLE;
        // The driver leaves aside what its header says is from another card or driver.
        VkPipelineCacheCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
            .initialDataSize = saved.size(),
            .pInitialData = saved.empty() ? nullptr : saved.data(),
        };
        VkResult result = vkCreatePipelineCache(m_device, &info, nullptr, &m_pipeline_cache);
        if (result != VK_SUCCESS && !saved.empty()) {
            info.initialDataSize = 0;
            info.pInitialData = nullptr;
            result = vkCreatePipelineCache(m_device, &info, nullptr, &m_pipeline_cache);
        }
        if (result != VK_SUCCESS) {
            m_pipeline_cache = VK_NULL_HANDLE;
        }
        return result == VK_SUCCESS;
    }

    std::vector<std::byte> pipeline_cache() const override {
        std::size_t size = 0;
        if (m_pipeline_cache == VK_NULL_HANDLE ||
            vkGetPipelineCacheData(m_device, m_pipeline_cache, &size, nullptr) != VK_SUCCESS) {
            return {};
        }
        std::vector<std::byte> data(size);
        if (vkGetPipelineCacheData(m_device, m_pipeline_cache, &size, data.data()) != VK_SUCCESS) {
            return {};
        }
        data.resize(size);
        return data;
    }

    std::string_view shader_file_suffix() const override {
        return ".spv";
    }

    // The device-local heaps, as the allocator sees them. With VK_EXT_memory_budget, usage is the
    // driver's figure for the whole program, swapchain included; without it, only what the
    // allocator itself holds, and the budget is its own estimate.
    std::optional<double> take_gpu_frame_seconds() override {
        if (m_gpu_frame_seconds.empty()) {
            return std::nullopt;
        }
        const double seconds = m_gpu_frame_seconds.front();
        m_gpu_frame_seconds.pop_front();
        return seconds;
    }

    std::optional<MemoryUsage> memory_usage() override {
        if (m_allocator == VK_NULL_HANDLE) {
            return std::nullopt;
        }
        // Setting the frame index is what makes the allocator fetch a fresh budget.
        vmaSetCurrentFrameIndex(m_allocator, ++m_memory_query_index);

        const VkPhysicalDeviceMemoryProperties* properties = nullptr;
        vmaGetMemoryProperties(m_allocator, &properties);
        std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
        vmaGetHeapBudgets(m_allocator, budgets.data());

        MemoryUsage usage;
        for (std::uint32_t heap = 0; heap < properties->memoryHeapCount; ++heap) {
            if ((properties->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                usage.used_bytes += budgets[heap].usage;
                usage.budget_bytes += budgets[heap].budget;
            }
        }
        return usage;
    }

    core::Result<BufferHandle> create_buffer(BufferUsage usage,
                                             std::span<const std::byte> contents) override {
        if (contents.empty()) {
            return invalid("A buffer can't be empty");
        }

        if (usage == BufferUsage::Storage && contents.size() % k_storage_element_size != 0) {
            return invalid("A storage buffer holds 16-byte elements");
        }
        // Mesh shaders read vertices as they do storage buffers (ADR 0194), and so do those that
        // move characters for rays to hit (ADR 0202).
        const VkBufferUsageFlags read_by_shaders = m_draws_meshes || m_traces_rays
                                                       ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                                       : VkBufferUsageFlags{0};
        const VkBufferUsageFlags kind =
            usage == BufferUsage::DynamicVertex
                ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                      (m_traces_rays ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : VkBufferUsageFlags{0})
            : usage == BufferUsage::Vertex ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | read_by_shaders
            : usage == BufferUsage::Index
                ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                // Draws may also read it as instances (ADR 0080).
                : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                      // And what to draw (ADR 0190).
                      VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        const VkBufferCreateInfo buffer_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = contents.size(),
            .usage = kind | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                     // Ray meshes are built from them (ADR 0200).
                     (m_traces_rays ? k_ray_input_usage : VkBufferUsageFlags{0}),
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo allocation_info{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};

        BufferResource resource{.usage = usage, .size = contents.size()};
        const VkResult result = vmaCreateBuffer(m_allocator, &buffer_info, &allocation_info,
                                                &resource.buffer, &resource.allocation, nullptr);
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating a buffer", result);
        }

        core::Result<StagingBuffer> staging = create_staging_buffer(contents);
        if (!staging.has_value()) {
            vmaDestroyBuffer(m_allocator, resource.buffer, resource.allocation);
            return staging.error();
        }

        const core::Result<void> uploaded = submit_upload(
            [&](VkCommandBuffer commands) {
                const VkBufferCopy region{.size = contents.size()};
                vkCmdCopyBuffer(commands, staging.value().buffer, resource.buffer, 1, &region);
                // Later submissions use it without anything else to wait for.
                const VkBufferMemoryBarrier ready{
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .buffer = resource.buffer,
                    .size = VK_WHOLE_SIZE,
                };
                vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 1, &ready,
                                     0, nullptr);
            },
            &staging.value());
        if (!uploaded.has_value()) {
            vmaDestroyBuffer(m_allocator, resource.buffer, resource.allocation);
            return uploaded.error();
        }
        resource.dynamic_size = usage == BufferUsage::DynamicVertex ? contents.size() : 0;
        return handle_cast<BufferTag>(m_buffers.create(resource));
    }

    bool supports_texture_format(TextureFormat format) const override {
        switch (format) {
        case TextureFormat::Rgba8Srgb:
        case TextureFormat::Rgba8Unorm:
            return true;
        case TextureFormat::Bc7Srgb:
        case TextureFormat::Bc7Unorm:
            return m_has_bc && can_sample(to_vulkan(format));
        case TextureFormat::Astc4x4Srgb:
        case TextureFormat::Astc4x4Unorm:
            return m_has_astc && can_sample(to_vulkan(format));
        case TextureFormat::Rgba16Float:
            return can_sample(to_vulkan(format));
        case TextureFormat::Rg11B10Float:
        case TextureFormat::Depth32Float:
            return false;
        case TextureFormat::Rgba32Float: {
            // Read texel by texel, so it needn't filter.
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(m_physical_device, VK_FORMAT_R32G32B32A32_SFLOAT,
                                                &properties);
            constexpr VkFormatFeatureFlags k_needed =
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            return (properties.optimalTilingFeatures & k_needed) == k_needed;
        }
        }
        return false;
    }

    bool supports_render_target(TextureFormat format) const override {
        if (is_compressed(format)) {
            return false;
        }
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(m_physical_device, vulkan_format(format), &properties);
        const VkFormatFeatureFlags needed =
            is_depth(format) ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
                             : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        return (properties.optimalTilingFeatures & needed) == needed;
    }

    core::Result<TextureHandle> create_texture(const TextureDesc& desc,
                                               std::span<const std::byte> pixels) override {
        core::Result<TextureResource> texture =
            desc.render_target && !texture_problem(desc, pixels.size()).has_value()
                ? create_render_target(desc, std::nullopt)
                : upload_texture(desc, pixels);
        if (!texture.has_value()) {
            return texture.error();
        }
        texture.value().format = desc.format;
        texture.value().extent = VkExtent2D{desc.width, desc.height};
        texture.value().dynamic = desc.dynamic && !desc.render_target;
        return handle_cast<TextureTag>(m_textures.create(texture.value()));
    }

    void destroy_texture(TextureHandle handle) override {
        const auto key = handle_cast<TextureResource>(handle);
        if (const TextureResource* const resource = m_textures.get(key)) {
            std::erase_if(m_target_framebuffers, [&](const TargetFramebuffer& target) {
                if (target.color != resource->view && target.depth != resource->view) {
                    return false;
                }
                retire(Retired{.framebuffer = target.framebuffer});
                return true;
            });
            retire(Retired{.image = resource->image,
                           .allocation = resource->allocation,
                           .view = resource->view});
            m_textures.destroy(key);
        }
    }

    core::Result<ShaderHandle> create_shader(ShaderStage stage,
                                             std::span<const std::byte> code) override {
        DREAM_PROFILE_ZONE("Create shader");
        if (code.empty() || code.size() % sizeof(std::uint32_t) != 0) {
            return invalid("Shader code is not valid SPIR-V");
        }

        // The bytes may come from any file buffer, so they are copied to get the required alignment.
        std::vector<std::uint32_t> words(code.size() / sizeof(std::uint32_t));
        std::memcpy(words.data(), code.data(), code.size());

        const VkShaderModuleCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = code.size(),
            .pCode = words.data(),
        };
        ShaderResource resource{.reads_storage =
                                    stage == ShaderStage::Fragment && declares_storage(words)};
        if (const VkResult result = vkCreateShaderModule(m_device, &info, nullptr, &resource.module);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a shader", result);
        }
        return handle_cast<ShaderTag>(m_shaders.create(resource));
    }

    bool supports_indirect_draws() const override {
#if defined(__APPLE__) && TARGET_OS_SIMULATOR
        // MoltenVK refuses them in the iPhone Simulator, whose GPU is older to Metal than any
        // iPhone's that games run on, and then loses the device.
        return false;
#else
        return true;
#endif
    }

    bool supports_mesh_draws() const override {
        return m_draws_meshes;
    }

    bool supports_compute() const override {
        return true;
    }

    core::Result<PipelineHandle> create_compute_pipeline(ShaderHandle compute_shader) override {
        DREAM_PROFILE_ZONE("Create compute pipeline");
        const ShaderResource* const shader =
            m_shaders.get(handle_cast<ShaderResource>(compute_shader));
        if (shader == nullptr) {
            return invalid("A compute pipeline needs a compute shader");
        }
        // The same layout as every other pipeline (ADR 0064).
        const VkComputePipelineCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage =
                VkPipelineShaderStageCreateInfo{
                    .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module = shader->module,
                    .pName = "main",
                },
            .layout = m_pipeline_layout,
        };
        PipelineResource resource{.compute = true};
        if (const VkResult result = vkCreateComputePipelines(m_device, m_pipeline_cache, 1, &info,
                                                             nullptr, &resource.pipeline);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a compute pipeline", result);
        }
        return handle_cast<PipelineTag>(m_pipelines.create(resource));
    }

    core::Result<PipelineHandle> create_pipeline(const PipelineDesc& desc) override {
        DREAM_PROFILE_ZONE("Create pipeline");
        if (m_render_pass == VK_NULL_HANDLE) {
            return invalid("A pipeline needs a surface to have been attached");
        }
        if (const auto problem = pipeline_problem(desc)) {
            return invalid(*problem);
        }
        for (const std::optional<TextureFormat> target : {desc.color_target, desc.depth_target}) {
            if (target.has_value() && !supports_render_target(*target)) {
                return invalid("This device can't draw into the pipeline's target formats");
            }
        }
        const bool meshes = desc.mesh_shader.is_valid();
        if (meshes && !m_draws_meshes) {
            return invalid("This device has no mesh shaders");
        }
        const ShaderResource* const vertex = m_shaders.get(
            handle_cast<ShaderResource>(meshes ? desc.mesh_shader : desc.vertex_shader));
        const ShaderResource* const task =
            m_shaders.get(handle_cast<ShaderResource>(desc.task_shader));
        const ShaderResource* const fragment =
            m_shaders.get(handle_cast<ShaderResource>(desc.fragment_shader));
        if (vertex == nullptr || (meshes && task == nullptr) ||
            (desc.fragment_shader.is_valid() && fragment == nullptr)) {
            return invalid("A pipeline needs valid shaders");
        }
        const bool into_window = !desc.color_target.has_value() && !desc.depth_target.has_value();
        VkRenderPass render_pass = m_render_pass;
        if (!into_window) {
            core::Result<VkRenderPass> pass = target_pass(
                TargetPassKey{.color = desc.color_target ? vulkan_format(*desc.color_target)
                                                         : VK_FORMAT_UNDEFINED,
                              .depth = desc.depth_target ? vulkan_format(*desc.depth_target)
                                                         : VK_FORMAT_UNDEFINED});
            if (!pass.has_value()) {
                return pass.error();
            }
            render_pass = pass.value();
        }
        const bool has_color = into_window || desc.color_target.has_value();

        // Specialization constant 0 tells fragment shaders that compare depth to filter the
        // results themselves, where the sampler can't (ADR 0081). Shaders without it ignore it.
        const VkBool32 shaders_filter_compares = m_depth_texture_filtered ? VK_FALSE : VK_TRUE;
        const VkSpecializationMapEntry filter_entry{
            .constantID = 0, .offset = 0, .size = sizeof(VkBool32)};
        const VkSpecializationInfo fragment_specialization{
            .mapEntryCount = 1,
            .pMapEntries = &filter_entry,
            .dataSize = sizeof(VkBool32),
            .pData = &shaders_filter_compares,
        };
        std::array<VkPipelineShaderStageCreateInfo, 3> stages{};
        std::uint32_t stage_count = 0;
        const auto add_stage = [&](VkShaderStageFlagBits stage, const ShaderResource& shader,
                                   const VkSpecializationInfo* specialization) {
            stages[stage_count] = VkPipelineShaderStageCreateInfo{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = stage,
                .module = shader.module,
                .pName = "main",
                .pSpecializationInfo = specialization,
            };
            ++stage_count;
        };
        if (task != nullptr) {
            add_stage(VK_SHADER_STAGE_TASK_BIT_EXT, *task, nullptr);
        }
        add_stage(meshes ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_VERTEX_BIT, *vertex,
                  nullptr);
        if (fragment != nullptr) {
            add_stage(VK_SHADER_STAGE_FRAGMENT_BIT, *fragment, &fragment_specialization);
        }

        // Binding 1 holds per-instance data, for instanced pipelines.
        const std::array<VkVertexInputBindingDescription, 2> bindings{
            VkVertexInputBindingDescription{
                .binding = 0,
                .stride = desc.vertex_stride,
                .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
            },
            VkVertexInputBindingDescription{
                .binding = 1,
                .stride = desc.instance_stride,
                .inputRate = VK_VERTEX_INPUT_RATE_INSTANCE,
            },
        };
        std::vector<VkVertexInputAttributeDescription> attributes;
        attributes.reserve(desc.attributes.size() + desc.instance_attributes.size());
        for (const VertexAttribute& attribute : desc.attributes) {
            attributes.push_back(VkVertexInputAttributeDescription{
                .location = attribute.location,
                .binding = 0,
                .format = to_vulkan(attribute.format),
                .offset = attribute.offset,
            });
        }
        for (const VertexAttribute& attribute : desc.instance_attributes) {
            attributes.push_back(VkVertexInputAttributeDescription{
                .location = attribute.location,
                .binding = 1,
                .format = to_vulkan(attribute.format),
                .offset = attribute.offset,
            });
        }

        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = desc.instance_stride > 0 ? 2u : 1u,
            .pVertexBindingDescriptions = bindings.data(),
            .vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size()),
            .pVertexAttributeDescriptions = attributes.data(),
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = desc.topology == PrimitiveTopology::Lines
                            ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                            : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        const VkPipelineViewportStateCreateInfo viewport{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = static_cast<VkCullModeFlags>(desc.cull == CullMode::Back
                                                         ? VK_CULL_MODE_BACK_BIT
                                                     : desc.cull == CullMode::Front
                                                         ? VK_CULL_MODE_FRONT_BIT
                                                         : VK_CULL_MODE_NONE),
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .depthBiasEnable =
                desc.depth_bias != 0.0f || desc.slope_depth_bias != 0.0f ? VK_TRUE : VK_FALSE,
            .depthBiasConstantFactor = desc.depth_bias,
            .depthBiasSlopeFactor = desc.slope_depth_bias,
            .lineWidth = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineDepthStencilStateCreateInfo depth{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = desc.depth_test ? VK_TRUE : VK_FALSE,
            .depthWriteEnable = desc.depth_test && desc.depth_write ? VK_TRUE : VK_FALSE,
            .depthCompareOp = desc.depth_compare == DepthCompare::Always ? VK_COMPARE_OP_ALWAYS
                                                                         : VK_COMPARE_OP_LESS,
        };
        const bool blends = desc.blend != BlendMode::Opaque;
        const VkPipelineColorBlendAttachmentState blend_attachment{
            .blendEnable = blends ? VK_TRUE : VK_FALSE,
            .srcColorBlendFactor = desc.blend == BlendMode::Alpha ? VK_BLEND_FACTOR_SRC_ALPHA
                                                                  : VK_BLEND_FACTOR_ONE,
            .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .colorBlendOp = VK_BLEND_OP_ADD,
            .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .alphaBlendOp = VK_BLEND_OP_ADD,
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        const VkPipelineColorBlendStateCreateInfo blend{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = has_color ? 1u : 0u,
            .pAttachments = &blend_attachment,
        };
        constexpr std::array dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size()),
            .pDynamicStates = dynamic_states.data(),
        };

        const VkGraphicsPipelineCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .stageCount = stage_count,
            .pStages = stages.data(),
            .pVertexInputState = meshes ? nullptr : &vertex_input,
            .pInputAssemblyState = meshes ? nullptr : &input_assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &rasterization,
            .pMultisampleState = &multisample,
            .pDepthStencilState = &depth,
            .pColorBlendState = &blend,
            .pDynamicState = &dynamic,
            .layout = m_pipeline_layout,
            .renderPass = render_pass,
        };

        PipelineResource resource{.fragment_reads_storage =
                                      fragment != nullptr && fragment->reads_storage,
                                  .color_target = desc.color_target,
                                  .depth_target = desc.depth_target};
        if (const VkResult result = vkCreateGraphicsPipelines(m_device, m_pipeline_cache, 1, &info,
                                                              nullptr, &resource.pipeline);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a pipeline", result);
        }
        return handle_cast<PipelineTag>(m_pipelines.create(resource));
    }

    // The GPU may still be drawing with these, so they are retired, and destroyed once it is done.
    void destroy_buffer(BufferHandle handle) override {
        const auto key = handle_cast<BufferResource>(handle);
        if (const BufferResource* const resource = m_buffers.get(key)) {
            retire(Retired{.buffer = resource->buffer, .allocation = resource->allocation});
            m_buffers.destroy(key);
        }
    }

    bool supports_ray_scenes() const override {
        return m_traces_rays;
    }

    core::Result<RayMeshHandle> create_ray_mesh(const RayMeshDesc& desc) override {
        if (!m_traces_rays) {
            return Device::create_ray_mesh(desc);
        }
        const BufferResource* const vertices =
            m_buffers.get(handle_cast<BufferResource>(desc.vertices));
        const BufferResource* const indices =
            m_buffers.get(handle_cast<BufferResource>(desc.indices));
        if (vertices == nullptr || indices == nullptr ||
            vertices->usage != (desc.changes ? BufferUsage::Storage : BufferUsage::Vertex) ||
            indices->usage != BufferUsage::Index) {
            return invalid("A ray mesh is made from a vertex buffer, or a storage buffer if it "
                           "changes, and an index buffer");
        }
        if (desc.vertex_stride < sizeof(float) * 3 || desc.vertex_stride % sizeof(float) != 0 ||
            vertices->size < desc.vertex_stride) {
            return invalid("A ray mesh's vertices start with a position of three floats");
        }
        if (desc.index_count == 0 || desc.index_count % 3 != 0 ||
            (std::uint64_t{desc.first_index} + desc.index_count) * sizeof(std::uint32_t) >
                indices->size) {
            return invalid("A ray mesh takes whole triangles of its index buffer");
        }
        RayMeshResource mesh{.desc = desc};
        const VkAccelerationStructureGeometryKHR geometry = ray_geometry(desc, *vertices, *indices);
        VkAccelerationStructureBuildGeometryInfoKHR build = ray_mesh_build(geometry, desc.changes);
        const std::uint32_t triangles = desc.index_count / 3;
        VkAccelerationStructureBuildSizesInfoKHR sizes{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(
            m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &triangles, &sizes);
        core::Result<RayStructure> made = make_ray_structure(
            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sizes.accelerationStructureSize);
        if (!made.has_value()) {
            return made.error();
        }
        mesh.built = made.value();
        const core::Handle<RayMeshResource> handle = m_ray_meshes.create(mesh);
        if (!desc.changes) {
            m_unbuilt_ray_meshes.push_back(handle);
        }
        return handle_cast<RayMeshTag>(handle);
    }

    void destroy_ray_mesh(RayMeshHandle handle) override {
        const auto key = handle_cast<RayMeshResource>(handle);
        if (const RayMeshResource* const mesh = m_ray_meshes.get(key)) {
            retire_ray_structure(mesh->built);
            m_ray_meshes.destroy(key);
        }
    }

    void destroy_shader(ShaderHandle handle) override {
        const auto key = handle_cast<ShaderResource>(handle);
        if (const ShaderResource* const resource = m_shaders.get(key)) {
            vkDestroyShaderModule(m_device, resource->module, nullptr);
            m_shaders.destroy(key);
        }
    }

    void destroy_pipeline(PipelineHandle handle) override {
        const auto key = handle_cast<PipelineResource>(handle);
        if (const PipelineResource* const resource = m_pipelines.get(key)) {
            retire(Retired{.pipeline = resource->pipeline});
            m_pipelines.destroy(key);
        }
    }

    core::Result<CommandList*> begin_frame() override {
        const auto no_frame = static_cast<CommandList*>(nullptr);

        // A lost surface needs the platform to provide a new window, through attach_surface.
        if (m_surface == VK_NULL_HANDLE || m_surface_lost) {
            return no_frame;
        }
        if (const core::Result<void> shown = read_presented(); !shown.has_value()) {
            return shown.error();
        }
        if (m_surface_lost) {
            return no_frame;
        }
        if (const bool pairs = m_pairs_asked && supports_frame_pairs(); pairs != m_pairs) {
            // The window then has more pictures, and the presenter shows them all.
            wait_idle();
            m_pairs = pairs;
            m_needs_new_swapchain = true;
            if (pairs) {
                m_presenter = std::thread([this] { show_frames(); });
            } else {
                stop_presenter();
            }
        }
        if (swapchain_is_outgrown()) {
            m_needs_new_swapchain = true;
        }
        if (m_needs_new_swapchain || m_swapchain == VK_NULL_HANDLE) {
            if (auto result = recreate_swapchain(); !result.has_value()) {
                return result.error();
            }
            if (m_swapchain == VK_NULL_HANDLE) {
                return no_frame;
            }
        }

        FrameResources& frame = m_frames[m_frame_index];
        // The presenter waits for this slot's fence too, before it shows the frame.
        wait_presented(frame.handed);
        VkResult result =
            vkWaitForFences(m_device, 1, &frame.in_flight, VK_TRUE,
                            std::numeric_limits<std::uint64_t>::max());
        if (result != VK_SUCCESS) {
            return vulkan_error("Waiting for the GPU", result);
        }
        // Every frame before the last one in flight has finished on the GPU now.
        ++m_frame_number;
        m_finished_submission = std::max(m_finished_submission, frame.submission);
        release_retired();
        read_frame_timestamps(frame);

        m_first_image.reset();
        result = acquire_image(frame.image_available, m_image_index);
        switch (result) {
        case VK_SUCCESS:
        case VK_SUBOPTIMAL_KHR:
            // Suboptimal is normal when Android rotates our image for us, so it is not acted on.
            break;
        case VK_ERROR_OUT_OF_DATE_KHR:
            m_needs_new_swapchain = true;
            return no_frame;
        case VK_ERROR_SURFACE_LOST_KHR:
            m_surface_lost = true;
            return no_frame;
        default:
            return vulkan_error("Getting a window image", result);
        }

        // Only after a successful acquire, or the next wait above would never finish.
        vkResetFences(m_device, 1, &frame.in_flight);
        vkResetCommandPool(m_device, frame.pool, 0);
        vkResetDescriptorPool(m_device, frame.descriptor_pool, 0);
        ++frame.pool_resets;
        // Combinations that stop being used are forgotten now and then, so the map stays small.
        if (frame.descriptor_sets.size() > k_max_descriptor_sets_per_frame * 4) {
            frame.descriptor_sets.clear();
        }
        frame.uniform_used = 0;
        frame.vertex_used = 0;
        m_uniform_offset = 0;
        m_draw_uniform_offset = 0;
        m_bound_textures = {};
        m_bound_texture_keys = {};
        m_bound_storage = {};
        m_bound_storage_keys = {};
        m_ray_scene_bound = false;
        m_descriptors_dirty = false;

        const VkCommandBufferBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        result = vkBeginCommandBuffer(frame.commands, &begin_info);
        if (result != VK_SUCCESS) {
            return vulkan_error("Starting a frame", result);
        }
        if (m_timestamps != VK_NULL_HANDLE) {
            const std::uint32_t first = m_frame_index * 2;
            vkCmdResetQueryPool(frame.commands, m_timestamps, first, 2);
            vkCmdWriteTimestamp(frame.commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_timestamps,
                                first);
        }
        m_recording = frame.commands;
        m_render_pass_ended = false;
        return static_cast<CommandList*>(this);
    }

    core::Result<void> end_frame() override {
        DREAM_VERIFY(m_recording != VK_NULL_HANDLE, "end_frame called without begin_frame");

        // The window's image is made ready to show by the render pass that draws into it. A frame
        // without one, as from a game that draws nothing, clears it to black instead, so a
        // defined picture is shown rather than an image in no layout at all.
        if (!m_render_pass_ended) {
            DREAM_VERIFY(!m_in_pass, "end_frame called inside a render pass");
            begin_render_pass(ClearColor{0.0f, 0.0f, 0.0f, 1.0f});
            end_render_pass();
        }

        FrameResources& frame = m_frames[m_frame_index];
        if (m_timestamps != VK_NULL_HANDLE) {
            vkCmdWriteTimestamp(frame.commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_timestamps,
                                m_frame_index * 2 + 1);
        }
        std::optional<Readback> readback;
        if (m_capture_requested && m_render_pass_ended) {
            m_capture_requested = false;
            readback = record_capture(frame.commands);
        }
        const auto drop_readback = [&] {
            if (readback.has_value()) {
                vmaDestroyBuffer(m_allocator, readback->buffer, readback->allocation);
            }
        };
        VkResult result = vkEndCommandBuffer(frame.commands);
        m_recording = VK_NULL_HANDLE;
        if (result != VK_SUCCESS) {
            drop_readback();
            return vulkan_error("Finishing a frame", result);
        }

        // The frame's only picture, or its first and its second.
        HandedFrame pictures{.drawn = frame.in_flight};
        std::array<VkSemaphore, 2> available{frame.image_available, frame.second_available};
        if (m_first_image.has_value()) {
            pictures.count = 2;
            pictures.images = {*m_first_image, m_image_index};
        } else {
            pictures.images[0] = m_image_index;
        }
        for (std::uint32_t index = 0; index < pictures.count; ++index) {
            pictures.ready[index] = m_render_finished[pictures.images[index]];
        }
        const std::array<VkPipelineStageFlags, 2> wait_stages{
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
        const VkSubmitInfo submit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = pictures.count,
            .pWaitSemaphores = available.data(),
            .pWaitDstStageMask = wait_stages.data(),
            .commandBufferCount = 1,
            .pCommandBuffers = &frame.commands,
            .signalSemaphoreCount = pictures.count,
            .pSignalSemaphores = pictures.ready.data(),
        };
        result = vkQueueSubmit(m_queue, 1, &submit, frame.in_flight);
        if (result != VK_SUCCESS) {
            drop_readback();
            return vulkan_error("Submitting a frame", result);
        }
        frame.submission = ++m_submissions;
        frame.timestamps_written = m_timestamps != VK_NULL_HANDLE;
        if (readback.has_value()) {
            finish_capture(*readback);
        }

        m_frame_index = (m_frame_index + 1) % k_frames_in_flight;
        if (m_presenter.joinable()) {
            {
                const std::scoped_lock lock(m_handed_mutex);
                m_to_show.push_back(pictures);
                frame.handed = ++m_handed;
            }
            m_handed_changed.notify_all();
            return {};
        }
        return presented(present_image(m_queue, pictures, 0));
    }

private:
    // What showing a picture came to, for the next frame to act on.
    core::Result<void> presented(VkResult result) {
        switch (result) {
        case VK_SUCCESS:
        case VK_SUBOPTIMAL_KHR:
            return {};
        case VK_ERROR_OUT_OF_DATE_KHR:
            m_needs_new_swapchain = true;
            return {};
        case VK_ERROR_SURFACE_LOST_KHR:
            m_surface_lost = true;
            return {};
        default:
            return vulkan_error("Presenting a frame", result);
        }
    }

    // Only the picture `index` of the frame. The caller sees to it that nothing else uses the
    // swapchain or the queue.
    VkResult present_image(VkQueue queue, const HandedFrame& frame, std::size_t index) {
        const VkPresentInfoKHR present{
            .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores = &frame.ready[index],
            .swapchainCount = 1,
            .pSwapchains = &m_swapchain,
            .pImageIndices = &frame.images[index],
        };
        return vkQueuePresentKHR(queue, &present);
    }

    // The next of the window's pictures to draw.
    VkResult acquire_image(VkSemaphore available, std::uint32_t& image) {
        if (!m_presenter.joinable()) {
            return vkAcquireNextImageKHR(m_device, m_swapchain,
                                         std::numeric_limits<std::uint64_t>::max(), available,
                                         VK_NULL_HANDLE, &image);
        }
        // Asked again and again, as waiting in one call would keep the presenter from showing the
        // very picture that is waited for.
        for (;;) {
            {
                const std::scoped_lock lock(m_swapchain_mutex);
                const VkResult result = vkAcquireNextImageKHR(m_device, m_swapchain, 0, available,
                                                              VK_NULL_HANDLE, &image);
                if (result != VK_NOT_READY && result != VK_TIMEOUT) {
                    return result;
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    }

    // How many pictures a window needs for frames of two: one on screen, two waiting to be shown
    // and two being drawn, or more where the window keeps more to itself.
    static std::uint32_t pair_images(const VkSurfaceCapabilitiesKHR& capabilities) {
        return std::max(capabilities.minImageCount + 3, 5u);
    }

    // The presenter's thread, while frames may have two pictures (ADR 0204). It shows a frame's
    // first picture as soon as both are drawn, and the second half a frame later, by a queue of its
    // own: this frame's queue is busy with the next one by then.
    void show_frames() {
        using Clock = std::chrono::steady_clock;
        using std::chrono::milliseconds;
        // Longer than this between two frames is a pause, and no guide to the next one.
        constexpr Clock::duration k_longest = milliseconds(100);
        // What a sleep may take too long by, which is waited for awake.
        constexpr Clock::duration k_late = milliseconds(2);
        std::optional<Clock::time_point> last_drawn;
        Clock::duration period{};
        for (;;) {
            HandedFrame frame;
            {
                std::unique_lock lock(m_handed_mutex);
                m_handed_changed.wait(lock,
                                      [this] { return m_presenter_stops || !m_to_show.empty(); });
                if (m_to_show.empty()) {
                    return;
                }
                frame = m_to_show.front();
                m_to_show.pop_front();
            }
            VkResult result = vkWaitForFences(m_device, 1, &frame.drawn, VK_TRUE,
                                              std::numeric_limits<std::uint64_t>::max());
            const Clock::time_point drawn = Clock::now();
            if (last_drawn.has_value()) {
                // A mean of the last few frames, as single ones vary.
                const Clock::duration took = drawn - *last_drawn;
                period = took > k_longest                    ? Clock::duration::zero()
                         : period == Clock::duration::zero() ? took
                                                             : period + (took - period) / 8;
            }
            last_drawn = drawn;
            for (std::uint32_t index = 0; index < frame.count && result >= VK_SUCCESS; ++index) {
                if (index == 1) {
                    const Clock::time_point due = drawn + period / 2;
                    std::this_thread::sleep_until(due - k_late);
                    while (Clock::now() < due) {
                        std::this_thread::yield();
                    }
                }
                const std::scoped_lock lock(m_swapchain_mutex);
                result = present_image(m_present_queue, frame, index);
            }
            {
                const std::scoped_lock lock(m_handed_mutex);
                ++m_shown;
                if (result < VK_SUCCESS && m_show_result == VK_SUCCESS) {
                    m_show_result = result;
                }
            }
            m_handed_changed.notify_all();
        }
    }

    // Waits until the presenter has shown this many of the frames handed to it.
    void wait_presented(std::uint64_t frames) {
        std::unique_lock lock(m_handed_mutex);
        m_handed_changed.wait(lock, [&] { return m_shown >= frames; });
    }

    core::Result<void> read_presented() {
        VkResult result = VK_SUCCESS;
        {
            const std::scoped_lock lock(m_handed_mutex);
            result = std::exchange(m_show_result, VK_SUCCESS);
        }
        return presented(result);
    }

    // Once it has shown everything, as after wait_idle.
    void stop_presenter() {
        if (!m_presenter.joinable()) {
            return;
        }
        {
            const std::scoped_lock lock(m_handed_mutex);
            m_presenter_stops = true;
        }
        m_handed_changed.notify_all();
        m_presenter.join();
        m_presenter_stops = false;
    }

public:
    bool capture_next_frame() override {
        if (!m_can_capture) {
            return false;
        }
        m_capture_requested = true;
        return true;
    }

    std::optional<CapturedFrame> take_captured_frame() override {
        return std::exchange(m_captured, std::nullopt);
    }

private:
    // A buffer the CPU can read, which a frame's image is copied into.
    struct Readback {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        const std::byte* memory = nullptr;
        VkExtent2D extent{};
    };

    // Records copying the swapchain image, which the render pass left ready to present, into a
    // readable buffer, and puts the image back as it was.
    std::optional<Readback> record_capture(VkCommandBuffer commands) {
        Readback readback{.extent = m_extent};
        const VkBufferCreateInfo buffer_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = VkDeviceSize{m_extent.width} * m_extent.height * 4,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo allocation_info{
            .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO,
        };
        VmaAllocationInfo allocated{};
        const VkResult result = vmaCreateBuffer(m_allocator, &buffer_info, &allocation_info,
                                                &readback.buffer, &readback.allocation, &allocated);
        if (result != VK_SUCCESS) {
            DREAM_LOG_WARNING("Could not capture a frame: {}",
                              vulkan_error("Making a readable buffer", result).message);
            return std::nullopt;
        }
        readback.memory = static_cast<const std::byte*>(allocated.pMappedData);

        const auto image_barrier = [&](VkImageLayout from, VkImageLayout to,
                                       VkAccessFlags from_access, VkAccessFlags to_access,
                                       VkPipelineStageFlags from_stage,
                                       VkPipelineStageFlags to_stage) {
            const VkImageMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = from_access,
                .dstAccessMask = to_access,
                .oldLayout = from,
                .newLayout = to,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_images[m_image_index],
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
            vkCmdPipelineBarrier(commands, from_stage, to_stage, 0, 0, nullptr, 0, nullptr, 1,
                                 &barrier);
        };
        image_barrier(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkBufferImageCopy region{
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {m_extent.width, m_extent.height, 1},
        };
        vkCmdCopyImageToBuffer(commands, m_images[m_image_index],
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
        image_barrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                      VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        const VkBufferMemoryBarrier host_read{
            .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = readback.buffer,
            .size = VK_WHOLE_SIZE,
        };
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &host_read, 0, nullptr);
        return readback;
    }

    // Waits for the submitted frame, then reads its copy into m_captured as RGBA.
    void finish_capture(const Readback& readback) {
        vkQueueWaitIdle(m_queue);
        vmaInvalidateAllocation(m_allocator, readback.allocation, 0, VK_WHOLE_SIZE);
        const bool bgra = m_surface_format.format == VK_FORMAT_B8G8R8A8_SRGB ||
                          m_surface_format.format == VK_FORMAT_B8G8R8A8_UNORM;
        CapturedFrame frame{.width = readback.extent.width, .height = readback.extent.height};
        const std::size_t pixel_count = std::size_t{frame.width} * frame.height;
        frame.pixels.resize(pixel_count * 4);
        for (std::size_t pixel = 0; pixel < pixel_count; ++pixel) {
            const std::byte* const in = readback.memory + pixel * 4;
            std::byte* const out = frame.pixels.data() + pixel * 4;
            out[0] = in[bgra ? 2 : 0];
            out[1] = in[1];
            out[2] = in[bgra ? 0 : 2];
            out[3] = std::byte{255};
        }
        vmaDestroyBuffer(m_allocator, readback.buffer, readback.allocation);
        m_captured = std::move(frame);
    }

    // Objects still alive when the device closes were never destroyed, which over a long session
    // or repeated loads is a leak.
    void warn_about_leftovers() const {
        if (m_ray_meshes.size() > 0) {
            DREAM_LOG_WARNING("The graphics device closed with {} ray meshes the game never "
                              "destroyed",
                              m_ray_meshes.size());
        }
        if (m_textures.size() + m_buffers.size() + m_shaders.size() + m_pipelines.size() > 0) {
            DREAM_LOG_WARNING("The graphics device closed with objects the game never destroyed: "
                              "{} textures, {} buffers, {} shaders and {} pipelines",
                              m_textures.size(), m_buffers.size(), m_shaders.size(),
                              m_pipelines.size());
        }
    }

    // A Mac package carries the Vulkan loader in its .app, beside MoltenVK (ADR 0085), so players
    // need no Vulkan SDK; an iOS program has MoltenVK linked in, with no loader at all (ADR 0088).
    // Elsewhere, and in Mac builds that aren't packaged, volk finds the system's loader.
    static bool load_packaged_loader() {
#if defined(__APPLE__) && TARGET_OS_IPHONE
        volkInitializeCustom(&vk_icdGetInstanceProcAddr);
        DREAM_LOG_INFO("Using MoltenVK, linked into the program");
        return true;
#elif defined(__APPLE__)
        void* const loader = dlopen("@executable_path/../Frameworks/libvulkan.1.dylib",
                                    RTLD_NOW | RTLD_LOCAL);
        if (loader == nullptr) {
            return false;
        }
        // The loader would also load the drivers of a Vulkan SDK installed on the Mac, a second
        // MoltenVK among them, so the app names its own, unless whoever runs it names others.
        if (std::getenv("VK_DRIVER_FILES") == nullptr &&
            std::getenv("VK_ICD_FILENAMES") == nullptr) {
            std::uint32_t size = 0;
            _NSGetExecutablePath(nullptr, &size);
            std::string program(size, '\0');
            if (_NSGetExecutablePath(program.data(), &size) == 0) {
                program.resize(std::strlen(program.c_str()));
                const std::string driver = program.substr(0, program.find_last_of('/')) +
                                           "/../Resources/vulkan/icd.d/MoltenVK_icd.json";
                setenv("VK_DRIVER_FILES", driver.c_str(), 0);
            }
        }
        const auto get_instance_proc_address = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            dlsym(loader, "vkGetInstanceProcAddr"));
        if (get_instance_proc_address == nullptr) {
            dlclose(loader);
            return false;
        }
        volkInitializeCustom(get_instance_proc_address);
        DREAM_LOG_INFO("Using the Vulkan loader in the app's Frameworks folder");
        return true;
#else
        return false;
#endif
    }

    core::Result<void> create_instance(const core::Config& config) {
        std::uint32_t api_version = VK_API_VERSION_1_0;
        if (vkEnumerateInstanceVersion != nullptr) {
            vkEnumerateInstanceVersion(&api_version);
        }
        if (api_version < VK_API_VERSION_1_1) {
            return core::Error{core::ErrorCode::Unknown, "Vulkan 1.1 is not available"};
        }

        std::vector<const char*> extensions{
            VK_KHR_SURFACE_EXTENSION_NAME,
#if defined(VK_USE_PLATFORM_WIN32_KHR)
            VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
            VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
#elif defined(VK_USE_PLATFORM_METAL_EXT)
            VK_EXT_METAL_SURFACE_EXTENSION_NAME,
#endif
        };
        // Vulkan on Metal, through MoltenVK, is a portability implementation: it doesn't have all
        // of Vulkan, so the loader lists its GPUs only to programs that ask for them.
        VkInstanceCreateFlags flags = 0;
        if (has_instance_extension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
            extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }

        std::vector<const char*> layers;
        const bool wants_validation =
            config.get_bool("rhi.vulkan.validation").value_or(k_validation_by_default);
        if (wants_validation && is_validation_available()) {
            layers.push_back(k_validation_layer);
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        const bool validating = !layers.empty();
        DREAM_LOG_INFO("Vulkan validation is {}", validating ? "on" : "off");

        const VkApplicationInfo application{
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pEngineName = "DreamEngine",
            .apiVersion = VK_API_VERSION_1_1,
        };
        const VkInstanceCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .flags = flags,
            .pApplicationInfo = &application,
            .enabledLayerCount = static_cast<std::uint32_t>(layers.size()),
            .ppEnabledLayerNames = layers.data(),
            .enabledExtensionCount = static_cast<std::uint32_t>(extensions.size()),
            .ppEnabledExtensionNames = extensions.data(),
        };
        if (const VkResult result = vkCreateInstance(&info, nullptr, &m_instance);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a Vulkan instance", result);
        }
        volkLoadInstance(m_instance);

        if (validating) {
            const VkDebugUtilsMessengerCreateInfoEXT messenger{
                .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                   VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
                .pfnUserCallback = &on_validation_message,
            };
            vkCreateDebugUtilsMessengerEXT(m_instance, &messenger, nullptr, &m_messenger);
        }
        return {};
    }

    [[nodiscard]] static bool is_validation_available() {
        std::uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> layers(count);
        vkEnumerateInstanceLayerProperties(&count, layers.data());
        return std::ranges::any_of(layers, [](const VkLayerProperties& layer) {
            return std::string_view(layer.layerName) == k_validation_layer;
        });
    }

    [[nodiscard]] static bool has_instance_extension(std::string_view name) {
        std::uint32_t count = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> extensions(count);
        vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data());
        return std::ranges::any_of(extensions, [name](const VkExtensionProperties& extension) {
            return std::string_view(extension.extensionName) == name;
        });
    }

    // A card of its own first, and one that only the processor imitates, such as llvmpipe, last.
    static int score_of(VkPhysicalDeviceType type) {
        switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return 5;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return 4;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            return 3;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return 1;
        default:
            return 2;
        }
    }

    core::Result<void> choose_physical_device() {
        std::uint32_t count = 0;
        vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

        int best_score = 0;
        for (VkPhysicalDevice device : devices) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(device, &properties);

            const std::optional<std::uint32_t> family = find_graphics_queue(device);
            if (properties.apiVersion < VK_API_VERSION_1_1 || !family.has_value() ||
                !supports_swapchain(device)) {
                continue;
            }

            const int score = score_of(properties.deviceType);
            if (score > best_score) {
                best_score = score;
                m_physical_device = device;
                m_queue_family = *family;
            }
        }

        if (m_physical_device == VK_NULL_HANDLE) {
            return core::Error{core::ErrorCode::Unknown, "No suitable Vulkan GPU was found"};
        }

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(m_physical_device, &properties);
        m_gpu_name = properties.deviceName;
        DREAM_LOG_INFO("Vulkan device: {} (Vulkan {}.{}.{})", properties.deviceName,
                       VK_API_VERSION_MAJOR(properties.apiVersion),
                       VK_API_VERSION_MINOR(properties.apiVersion),
                       VK_API_VERSION_PATCH(properties.apiVersion));
        find_features(properties);
        choose_depth_texture_format();
        return {};
    }

    void find_features(const VkPhysicalDeviceProperties& properties) {
        // The rest's memory is the computer's.
        if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            VkPhysicalDeviceMemoryProperties memory{};
            vkGetPhysicalDeviceMemoryProperties(m_physical_device, &memory);
            for (std::uint32_t index = 0; index < memory.memoryHeapCount; ++index) {
                const VkMemoryHeap& heap = memory.memoryHeaps[index];
                if ((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                    m_features.video_memory_bytes =
                        std::max<std::uint64_t>(m_features.video_memory_bytes, heap.size);
                }
            }
        }
        // A driver may list an extension whose feature the card lacks, so both are asked.
        const bool may_trace =
            has_extension(m_physical_device, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
            has_extension(m_physical_device, VK_KHR_RAY_QUERY_EXTENSION_NAME);
        const bool may_address =
            has_extension(m_physical_device, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
        const bool may_mesh = has_extension(m_physical_device, VK_EXT_MESH_SHADER_EXTENSION_NAME);
        VkPhysicalDeviceMeshShaderFeaturesEXT mesh{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
        VkPhysicalDeviceRayQueryFeaturesKHR rays{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        VkPhysicalDeviceBufferDeviceAddressFeaturesKHR addresses{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR};
        VkPhysicalDeviceDescriptorIndexingFeaturesEXT indexing{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 asked{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        if (may_mesh) {
            mesh.pNext = std::exchange(asked.pNext, &mesh);
        }
        if (may_trace) {
            rays.pNext = std::exchange(asked.pNext, &rays);
            structures.pNext = std::exchange(asked.pNext, &structures);
        }
        const bool may_index =
            has_extension(m_physical_device, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
        if (may_index) {
            indexing.pNext = std::exchange(asked.pNext, &indexing);
        }
        if (may_address) {
            addresses.pNext = std::exchange(asked.pNext, &addresses);
        }
        vkGetPhysicalDeviceFeatures2(m_physical_device, &asked);
        m_features.ray_tracing = rays.rayQuery == VK_TRUE;
        m_features.mesh_shaders = mesh.meshShader == VK_TRUE;
        // Their shaders are SPIR-V 1.4, which Vulkan 1.1 has as an extension that needs another.
        const bool newer_shaders =
            has_extension(m_physical_device, VK_KHR_SPIRV_1_4_EXTENSION_NAME) &&
            has_extension(m_physical_device, VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME);
        m_draws_meshes = m_features.mesh_shaders && mesh.taskShader == VK_TRUE && newer_shaders;
        // Only for projects that ask, as it turns on much of the driver (ADR 0200).
        m_traces_rays =
            m_wants_rays && m_features.ray_tracing && newer_shaders &&
            structures.accelerationStructure == VK_TRUE &&
            addresses.bufferDeviceAddress == VK_TRUE &&
            has_extension(m_physical_device, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) &&
            // For the textures of what rays hit, which a shader picks by number (ADR 0202).
            may_index && indexing.shaderSampledImageArrayNonUniformIndexing == VK_TRUE &&
            indexing.descriptorBindingPartiallyBound == VK_TRUE &&
            indexing.runtimeDescriptorArray == VK_TRUE && asked.features.shaderInt64 == VK_TRUE;
        if (m_traces_rays) {
            VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
            VkPhysicalDeviceProperties2 read{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &limits};
            vkGetPhysicalDeviceProperties2(m_physical_device, &read);
            m_ray_scratch_alignment =
                std::max<VkDeviceSize>(limits.minAccelerationStructureScratchOffsetAlignment, 1);
            // With room for the other textures that a shader reads.
            const VkPhysicalDeviceLimits& most = read.properties.limits;
            m_ray_texture_room =
                std::min({k_most_ray_textures, most.maxPerStageDescriptorSampledImages / 2,
                          most.maxDescriptorSetSampledImages / 2, most.maxPerStageResources / 2});
        } else if (m_wants_rays) {
            DREAM_LOG_INFO("This graphics card can't trace rays");
        }
    }

    // Depth textures, such as shadow maps, are read with filtered comparisons, which blend the
    // comparisons of the texels around a point: in D32_SFLOAT where the GPU filters it, else in
    // X8_D24_UNORM_PACK32 where it filters that, as Adreno GPUs do (ADR 0081). Where neither
    // filters, as on Xclipse GPUs, D32_SFLOAT, compared at the nearest texel, and the shaders
    // filter, which filters_depth_compares tells the renderer.
    void choose_depth_texture_format() {
        constexpr VkFormatFeatureFlags k_needed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                                  VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                                  VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        m_depth_texture_format = VK_FORMAT_D32_SFLOAT;
        m_depth_texture_filtered = false;
        for (const VkFormat format : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32}) {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(m_physical_device, format, &properties);
            if ((properties.optimalTilingFeatures & k_needed) == k_needed) {
                m_depth_texture_format = format;
                m_depth_texture_filtered = true;
                break;
            }
        }
        if (m_depth_texture_format != VK_FORMAT_D32_SFLOAT) {
            DREAM_LOG_INFO(
                "Depth textures are 24-bit, which this GPU filters, unlike 32-bit float");
        } else if (!m_depth_texture_filtered) {
            DREAM_LOG_INFO("This GPU can't filter depth comparisons; shaders filter shadows");
        }
    }

    // A texture format's Vulkan format: depth textures in the one chosen for this GPU.
    [[nodiscard]] VkFormat vulkan_format(TextureFormat format) const {
        return format == TextureFormat::Depth32Float ? m_depth_texture_format : to_vulkan(format);
    }

    bool filters_depth_compares() const override {
        return m_depth_texture_filtered;
    }

    [[nodiscard]] static std::optional<std::uint32_t> find_graphics_queue(VkPhysicalDevice device) {
        std::uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());

        for (std::uint32_t index = 0; index < count; ++index) {
            if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                return index;
            }
        }
        return std::nullopt;
    }

    // The family of a queue besides the one that draws: a second of the same, as NVIDIA's cards
    // have, or else one that computes, as AMD's have. Whether it can show a window's pictures is
    // known once there is a window.
    [[nodiscard]] std::optional<std::uint32_t> find_present_queue() const {
        std::uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(m_physical_device, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(m_physical_device, &count, families.data());
        if (families[m_queue_family].queueCount > 1) {
            return m_queue_family;
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            if (index != m_queue_family &&
                (families[index].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) {
                return index;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] static bool supports_swapchain(VkPhysicalDevice device) {
        return has_extension(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    [[nodiscard]] static bool has_extension(VkPhysicalDevice device, std::string_view name) {
        std::uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> extensions(count);
        vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data());
        return std::ranges::any_of(extensions, [name](const VkExtensionProperties& extension) {
            return std::string_view(extension.extensionName) == name;
        });
    }

    // GPU timing, for take_gpu_frame_seconds: each frame slot owns two timestamps, written at the
    // start and end of its commands, and read once the slot's fence says the GPU has finished.
    // Optional, so a queue without timestamps only turns timing off.
    void create_timestamps(const VkPhysicalDeviceProperties& properties) {
        std::uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(m_physical_device, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(m_physical_device, &count, families.data());
        const std::uint32_t valid_bits =
            m_queue_family < count ? families[m_queue_family].timestampValidBits : 0;
        if (valid_bits == 0 || properties.limits.timestampPeriod <= 0.0f) {
            DREAM_LOG_INFO("This GPU's queue has no timestamps, so GPU time isn't measured");
            return;
        }

        const VkQueryPoolCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = k_frames_in_flight * 2,
        };
        if (vkCreateQueryPool(m_device, &info, nullptr, &m_timestamps) != VK_SUCCESS) {
            m_timestamps = VK_NULL_HANDLE;
            return;
        }
        // Timestamps wrap around after `valid_bits` bits, and count ticks of this many nanoseconds.
        m_timestamp_mask =
            valid_bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << valid_bits) - 1;
        m_timestamp_period_ns = properties.limits.timestampPeriod;
    }

    // The slot's fence has signaled, so its timestamps are ready, and reading doesn't wait.
    void read_frame_timestamps(FrameResources& frame) {
        if (!frame.timestamps_written) {
            return;
        }
        frame.timestamps_written = false;
        const auto slot = static_cast<std::uint32_t>(&frame - m_frames.data());
        std::array<std::uint64_t, 2> ticks{};
        const VkResult result = vkGetQueryPoolResults(
            m_device, m_timestamps, slot * 2, 2, sizeof(ticks), ticks.data(),
            sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT);
        if (result != VK_SUCCESS) {
            return;
        }
        if (m_gpu_frame_seconds.size() == k_kept_gpu_frame_times) {
            m_gpu_frame_seconds.pop_front();
        }
        const std::uint64_t elapsed = (ticks[1] - ticks[0]) & m_timestamp_mask;
        m_gpu_frame_seconds.push_back(static_cast<double>(elapsed) *
                                      static_cast<double>(m_timestamp_period_ns) * 1e-9);
    }

    core::Result<void> create_device() {
        constexpr std::array k_priorities{1.0f, 1.0f};
        std::vector<VkDeviceQueueCreateInfo> queues{{
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = m_queue_family,
            .queueCount = 1,
            .pQueuePriorities = k_priorities.data(),
        }};
        // One more that only shows pictures, for frames of two (ADR 0204).
        const std::optional<std::uint32_t> present_family =
            m_wants_pairs ? find_present_queue() : std::nullopt;
        if (present_family == m_queue_family) {
            queues[0].queueCount = 2;
        } else if (present_family.has_value()) {
            VkDeviceQueueCreateInfo other = queues[0];
            other.queueFamilyIndex = *present_family;
            queues.push_back(other);
        }
        // The memory budget extension is optional. It lets memory_usage report what the driver
        // says the program uses, for profiling.
        std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        const bool has_memory_budget =
            has_extension(m_physical_device, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        if (has_memory_budget) {
            extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        }
        // A portability implementation, such as MoltenVK, lists what it lacks in this extension,
        // which Vulkan requires a program to turn on wherever a GPU has it.
        if (has_extension(m_physical_device, k_portability_subset)) {
            extensions.push_back(k_portability_subset.data());
        }
        VkPhysicalDeviceMeshShaderFeaturesEXT mesh{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
            .taskShader = VK_TRUE,
            .meshShader = VK_TRUE,
        };
        VkPhysicalDeviceDescriptorIndexingFeaturesEXT indexing{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT,
            .shaderSampledImageArrayNonUniformIndexing = VK_TRUE,
            .descriptorBindingPartiallyBound = VK_TRUE,
            .runtimeDescriptorArray = VK_TRUE,
        };
        VkPhysicalDeviceRayQueryFeaturesKHR rays{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
            .pNext = &indexing,
            .rayQuery = VK_TRUE,
        };
        VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
            .pNext = &rays,
            .accelerationStructure = VK_TRUE,
        };
        VkPhysicalDeviceBufferDeviceAddressFeaturesKHR addresses{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR,
            .pNext = &structures,
            .bufferDeviceAddress = VK_TRUE,
        };
        const void* more = nullptr;
        if (m_draws_meshes) {
            extensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
            more = &mesh;
        }
        if (m_traces_rays) {
            extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
            extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
            extensions.push_back(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
            extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
            extensions.push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
            indexing.pNext = std::exchange(more, &addresses) != nullptr ? &mesh : nullptr;
        }
        if (m_draws_meshes || m_traces_rays) {
            extensions.push_back(VK_KHR_SPIRV_1_4_EXTENSION_NAME);
            extensions.push_back(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME);
        }
        // Compressed textures need their feature turned on: BC on PCs, ASTC on phones. Each is
        // used only where the GPU has it.
        VkPhysicalDeviceFeatures available{};
        vkGetPhysicalDeviceFeatures(m_physical_device, &available);
        const VkPhysicalDeviceFeatures enabled{
            .textureCompressionASTC_LDR = available.textureCompressionASTC_LDR,
            .textureCompressionBC = available.textureCompressionBC,
            .shaderInt64 = m_traces_rays ? VK_TRUE : VK_FALSE,
        };
        m_has_bc = available.textureCompressionBC == VK_TRUE;
        m_has_astc = available.textureCompressionASTC_LDR == VK_TRUE;
        const VkDeviceCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            .pNext = more,
            .queueCreateInfoCount = static_cast<std::uint32_t>(queues.size()),
            .pQueueCreateInfos = queues.data(),
            .enabledExtensionCount = static_cast<std::uint32_t>(extensions.size()),
            .ppEnabledExtensionNames = extensions.data(),
            .pEnabledFeatures = &enabled,
        };
        if (const VkResult result = vkCreateDevice(m_physical_device, &info, nullptr, &m_device);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a Vulkan device", result);
        }
        volkLoadDevice(m_device);
        vkGetDeviceQueue(m_device, m_queue_family, 0, &m_queue);
        if (present_family.has_value()) {
            m_present_family = *present_family;
            vkGetDeviceQueue(m_device, m_present_family, queues[0].queueCount - 1,
                             &m_present_queue);
        }

        const VmaVulkanFunctions functions{
            .vkGetInstanceProcAddr = vkGetInstanceProcAddr,
            .vkGetDeviceProcAddr = vkGetDeviceProcAddr,
        };
        const VmaAllocatorCreateInfo allocator{
            .flags = (has_memory_budget ? static_cast<VmaAllocatorCreateFlags>(
                                              VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT)
                                        : VmaAllocatorCreateFlags{0}) |
                     (m_traces_rays ? static_cast<VmaAllocatorCreateFlags>(
                                          VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT)
                                    : VmaAllocatorCreateFlags{0}),
            .physicalDevice = m_physical_device,
            .device = m_device,
            .pVulkanFunctions = &functions,
            .instance = m_instance,
            .vulkanApiVersion = VK_API_VERSION_1_1,
        };
        if (const VkResult result = vmaCreateAllocator(&allocator, &m_allocator);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the memory allocator", result);
        }

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(m_physical_device, &properties);
        m_uniform_alignment =
            std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 1);
        create_timestamps(properties);

        // One sampler per slot, as ADR 0027 lists them. Depth compares are filtered where the
        // depth textures' format can be, and fall back to the nearest texel elsewhere (ADR 0081).
        const VkFilter compare_filter = m_depth_texture_filtered ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        for (std::uint32_t slot = 0; slot < k_texture_slots; ++slot) {
            const bool shadow = slot_sampler(slot) == SlotSampler::ShadowCompare;
            const bool repeat = slot_sampler(slot) == SlotSampler::Repeat;
            const VkSamplerAddressMode address = repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT
                                                        : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            const VkFilter filter = shadow ? compare_filter : VK_FILTER_LINEAR;
            const VkSamplerCreateInfo sampler{
                .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter = filter,
                .minFilter = filter,
                .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                .addressModeU = address,
                .addressModeV = address,
                .addressModeW = address,
                .compareEnable = shadow ? VK_TRUE : VK_FALSE,
                .compareOp = shadow ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_NEVER,
                .maxLod = repeat ? VK_LOD_CLAMP_NONE : 0.0f,
            };
            if (const VkResult result =
                    vkCreateSampler(m_device, &sampler, nullptr, &m_samplers[slot]);
                result != VK_SUCCESS) {
                return vulkan_error("Creating the samplers", result);
            }
        }
        // One layout for every pipeline: a uniform block, a texture per slot at bindings 1 to 7, 9
        // and 14 to 20 (ADR 0027, 0033, 0040, 0163), the per-draw block at binding 8 (ADR 0036),
        // and push constants. Compute shaders see them too, and storage buffers are at bindings 10
        // to 13 (ADR 0064).
        const VkShaderStageFlags all_stages =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
            VK_SHADER_STAGE_COMPUTE_BIT |
            (m_draws_meshes ? VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT
                            : VkShaderStageFlags{0});
        std::array<VkDescriptorSetLayoutBinding, 3 + k_texture_slots + k_storage_slots> bindings{};
        bindings[0] = VkDescriptorSetLayoutBinding{
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            .descriptorCount = 1,
            .stageFlags = all_stages,
        };
        for (std::uint32_t slot = 0; slot < k_texture_slots; ++slot) {
            // The shadow slot's comparison sampler is part of the layout, as Vulkan on Metal
            // needs: MoltenVK takes comparison samplers only that way. It is the same sampler
            // every write would give it.
            const bool shadow = slot_sampler(slot) == SlotSampler::ShadowCompare;
            bindings[1 + slot] = VkDescriptorSetLayoutBinding{
                .binding = texture_binding(slot),
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = all_stages,
                .pImmutableSamplers = shadow ? &m_samplers[slot] : nullptr,
            };
        }
        for (std::uint32_t slot = 0; slot < k_storage_slots; ++slot) {
            bindings[2 + k_texture_slots + slot] = VkDescriptorSetLayoutBinding{
                .binding = storage_binding(slot),
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .descriptorCount = 1,
                .stageFlags = all_stages,
            };
        }
        static_assert(texture_binding(6) + 1 == k_draw_uniform_binding &&
                      texture_binding(7) == k_draw_uniform_binding + 1 &&
                      texture_binding(8) == storage_binding(k_storage_slots));
        bindings[1 + k_texture_slots] = VkDescriptorSetLayoutBinding{
            .binding = k_draw_uniform_binding,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            .descriptorCount = 1,
            .stageFlags = all_stages,
        };
        // Last, as only devices that trace rays have it (ADR 0200).
        static_assert(k_ray_scene_binding > texture_binding(k_texture_slots - 1));
        bindings.back() = VkDescriptorSetLayoutBinding{
            .binding = k_ray_scene_binding,
            .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
            .descriptorCount = 1,
            .stageFlags = all_stages,
        };
        const VkDescriptorSetLayoutCreateInfo descriptor_layout{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = static_cast<std::uint32_t>(bindings.size()) - (m_traces_rays ? 0 : 1),
            .pBindings = bindings.data(),
        };
        if (const VkResult result = vkCreateDescriptorSetLayout(m_device, &descriptor_layout,
                                                                nullptr, &m_descriptor_layout);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the descriptor layout", result);
        }
        if (m_traces_rays) {
            if (core::Result<void> made = make_ray_layout(all_stages); !made.has_value()) {
                return made;
            }
        }

        const VkPushConstantRange push_constants{
            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            .size = k_max_push_constant_size,
        };
        static_assert(k_ray_surface_set == 1);
        const std::array layouts{m_descriptor_layout, m_ray_layout};
        const VkPipelineLayoutCreateInfo layout{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = m_traces_rays ? 2u : 1u,
            .pSetLayouts = layouts.data(),
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push_constants,
        };
        if (const VkResult result =
                vkCreatePipelineLayout(m_device, &layout, nullptr, &m_pipeline_layout);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the pipeline layout", result);
        }

        // Depth read outside the shadow slot, such as for soft particles: unfiltered, as phones
        // can't filter depth, and clamped.
        const VkSamplerCreateInfo depth_read{
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_NEAREST,
            .minFilter = VK_FILTER_NEAREST,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .compareEnable = VK_FALSE,
            .compareOp = VK_COMPARE_OP_NEVER,
            .maxLod = 0.0f,
        };
        if (const VkResult result =
                vkCreateSampler(m_device, &depth_read, nullptr, &m_depth_read_sampler);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the samplers", result);
        }

        const VkCommandPoolCreateInfo upload_pool{
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
            .queueFamilyIndex = m_queue_family,
        };
        if (const VkResult result = vkCreateCommandPool(m_device, &upload_pool, nullptr, &m_upload_pool);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the upload pool", result);
        }
        return {};
    }

    void retire_ray_structure(const RayStructure& made) {
        if (made.structure != VK_NULL_HANDLE) {
            retire(Retired{
                .buffer = made.buffer, .allocation = made.allocation, .structure = made.structure});
        }
    }

    void retire_memory(const AddressedBuffer& memory) {
        if (memory.buffer != VK_NULL_HANDLE) {
            retire(Retired{.buffer = memory.buffer, .allocation = memory.allocation});
        }
    }

    // At once, when nothing uses it.
    void destroy_ray_structure(const RayStructure& made) {
        if (made.structure != VK_NULL_HANDLE) {
            vkDestroyAccelerationStructureKHR(m_device, made.structure, nullptr);
            vmaDestroyBuffer(m_allocator, made.buffer, made.allocation);
        }
    }

    [[nodiscard]] VkDeviceAddress address_of(VkBuffer buffer) const {
        const VkBufferDeviceAddressInfoKHR info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO_KHR, .buffer = buffer};
        return vkGetBufferDeviceAddressKHR(m_device, &info);
    }

    core::Result<AddressedBuffer> make_memory(VkDeviceSize size, VkBufferUsageFlags usage,
                                              VkDeviceSize alignment, bool written) {
        const VkBufferCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo how{
            .flags = written ? static_cast<VmaAllocationCreateFlags>(
                                   VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                   VMA_ALLOCATION_CREATE_MAPPED_BIT)
                             : VmaAllocationCreateFlags{0},
            .usage = written ? VMA_MEMORY_USAGE_AUTO : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        };
        AddressedBuffer memory;
        VmaAllocationInfo allocated{};
        if (const VkResult result =
                vmaCreateBufferWithAlignment(m_allocator, &info, &how, alignment, &memory.buffer,
                                             &memory.allocation, &allocated);
            result != VK_SUCCESS) {
            return vulkan_error("Making memory for ray tracing", result);
        }
        memory.mapped = static_cast<std::byte*>(allocated.pMappedData);
        memory.address = address_of(memory.buffer);
        return memory;
    }

    core::Result<RayStructure> make_ray_structure(VkAccelerationStructureTypeKHR type,
                                                  VkDeviceSize size) {
        // At a multiple of 256 bytes, as Vulkan asks.
        const core::Result<AddressedBuffer> memory =
            make_memory(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 256, false);
        if (!memory.has_value()) {
            return memory.error();
        }
        RayStructure made{.buffer = memory.value().buffer, .allocation = memory.value().allocation};
        const VkAccelerationStructureCreateInfoKHR info{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
            .buffer = made.buffer,
            .size = size,
            .type = type,
        };
        if (const VkResult result =
                vkCreateAccelerationStructureKHR(m_device, &info, nullptr, &made.structure);
            result != VK_SUCCESS) {
            vmaDestroyBuffer(m_allocator, made.buffer, made.allocation);
            return vulkan_error("Making what rays hit", result);
        }
        const VkAccelerationStructureDeviceAddressInfoKHR where{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
            .accelerationStructure = made.structure,
        };
        made.address = vkGetAccelerationStructureDeviceAddressKHR(m_device, &where);
        return made;
    }

    [[nodiscard]] VkAccelerationStructureGeometryKHR
    ray_geometry(const RayMeshDesc& desc, const BufferResource& vertices,
                 const BufferResource& indices) const {
        VkAccelerationStructureGeometryKHR geometry{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
            .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
        };
        geometry.geometry.triangles = VkAccelerationStructureGeometryTrianglesDataKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
            .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
            .vertexData = {.deviceAddress = address_of(vertices.buffer)},
            .vertexStride = desc.vertex_stride,
            .maxVertex = static_cast<std::uint32_t>(vertices.size / desc.vertex_stride) - 1,
            .indexType = VK_INDEX_TYPE_UINT32,
            .indexData = {.deviceAddress = address_of(indices.buffer)},
        };
        return geometry;
    }

    // One that `changes` is built in every frame, so quickly rather than well.
    [[nodiscard]] static VkAccelerationStructureBuildGeometryInfoKHR
    ray_mesh_build(const VkAccelerationStructureGeometryKHR& geometry, bool changes = false) {
        return VkAccelerationStructureBuildGeometryInfoKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
            .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
            .flags = static_cast<VkBuildAccelerationStructureFlagsKHR>(
                changes ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
                        : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR),
            .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
            .geometryCount = 1,
            .pGeometries = &geometry,
        };
    }

    // The descriptor set of what shaders read where a ray hits (ADR 0202), one for each frame.
    core::Result<void> make_ray_layout(VkShaderStageFlags stages) {
        const std::array bindings{
            VkDescriptorSetLayoutBinding{.binding = 0,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                         .descriptorCount = 1,
                                         .stageFlags = stages},
            VkDescriptorSetLayoutBinding{.binding = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
                                         .descriptorCount = 1,
                                         .stageFlags = stages,
                                         .pImmutableSamplers = &m_samplers[0]},
            VkDescriptorSetLayoutBinding{.binding = 2,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                         .descriptorCount = m_ray_texture_room,
                                         .stageFlags = stages},
        };
        // Only as many textures are written as a frame has.
        constexpr std::array<VkDescriptorBindingFlagsEXT, 3> flags{
            0, 0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT_EXT};
        const VkDescriptorSetLayoutBindingFlagsCreateInfoEXT partly{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO_EXT,
            .bindingCount = static_cast<std::uint32_t>(flags.size()),
            .pBindingFlags = flags.data(),
        };
        const VkDescriptorSetLayoutCreateInfo layout{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext = &partly,
            .bindingCount = static_cast<std::uint32_t>(bindings.size()),
            .pBindings = bindings.data(),
        };
        if (const VkResult result =
                vkCreateDescriptorSetLayout(m_device, &layout, nullptr, &m_ray_layout);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the layout of what rays hit", result);
        }
        const std::array sizes{
            VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, k_frames_in_flight},
            VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLER, k_frames_in_flight},
            VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 k_frames_in_flight * m_ray_texture_room},
        };
        const VkDescriptorPoolCreateInfo pool{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = k_frames_in_flight,
            .poolSizeCount = static_cast<std::uint32_t>(sizes.size()),
            .pPoolSizes = sizes.data(),
        };
        if (const VkResult result = vkCreateDescriptorPool(m_device, &pool, nullptr, &m_ray_pool);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the descriptors of what rays hit", result);
        }
        for (FrameResources& frame : m_frames) {
            const VkDescriptorSetAllocateInfo allocate{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = m_ray_pool,
                .descriptorSetCount = 1,
                .pSetLayouts = &m_ray_layout,
            };
            if (const VkResult result =
                    vkAllocateDescriptorSets(m_device, &allocate, &frame.ray_set);
                result != VK_SUCCESS) {
                return vulkan_error("Creating the descriptors of what rays hit", result);
            }
        }
        return {};
    }

    // Where a texture is in the array that shaders pick from, which `m_ray_texture_places` keeps
    // for the scene being made. 0, the white one, for none, and for those there is no room for.
    std::uint32_t ray_texture_place(TextureHandle handle) {
        const TextureResource* const texture =
            handle.is_valid() ? m_textures.get(handle_cast<TextureResource>(handle)) : nullptr;
        if (texture == nullptr || is_depth(texture->format)) {
            return 0;
        }
        const std::uint64_t key = (std::uint64_t{handle.index} << 32) | handle.generation;
        const auto next = static_cast<std::uint32_t>(m_ray_texture_places.size()) + 1;
        if (const auto found = m_ray_texture_places.find(key);
            found != m_ray_texture_places.end()) {
            return found->second;
        }
        if (next >= m_ray_texture_room) {
            return 0;
        }
        m_ray_texture_places.emplace(key, next);
        m_ray_texture_writes.emplace_back(key, texture->view);
        return next;
    }

    // Puts the scene's textures into the frame's set, which no frame on the graphics card uses.
    void write_ray_textures(FrameResources& frame) {
        std::vector<VkDescriptorImageInfo> images;
        std::vector<VkWriteDescriptorSet> writes;
        images.reserve(m_ray_texture_writes.size() + 1);
        writes.reserve(images.capacity());
        if (frame.ray_textures.size() < m_ray_texture_writes.size() + 1) {
            frame.ray_textures.resize(m_ray_texture_writes.size() + 1);
        }
        const auto write = [&](std::uint32_t place, std::uint64_t key, VkImageView view) {
            if (std::exchange(frame.ray_textures[place], key) == key) {
                return;
            }
            images.push_back(
                {.imageView = view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            writes.push_back({.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                              .dstSet = frame.ray_set,
                              .dstBinding = 2,
                              .dstArrayElement = place,
                              .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                              .pImageInfo = &images.back()});
        };
        // No texture's handle is this.
        write(0, ~std::uint64_t{0}, m_white_texture.view);
        for (std::size_t index = 0; index < m_ray_texture_writes.size(); ++index) {
            write(static_cast<std::uint32_t>(index) + 1, m_ray_texture_writes[index].first,
                  m_ray_texture_writes[index].second);
        }
        if (!writes.empty()) {
            vkUpdateDescriptorSets(m_device, static_cast<std::uint32_t>(writes.size()),
                                   writes.data(), 0, nullptr);
        }
    }

    // Builds the ray meshes made since the last scene, and those of `instances` that change, side
    // by side.
    core::Result<void> build_ray_meshes(std::span<const RayInstance> instances) {
        std::vector<core::Handle<RayMeshResource>> wanted = m_unbuilt_ray_meshes;
        bool any_changes = false;
        for (const RayInstance& instance : instances) {
            const auto handle = handle_cast<RayMeshResource>(instance.mesh);
            RayMeshResource* const mesh = m_ray_meshes.get(handle);
            if (mesh != nullptr && mesh->desc.changes && mesh->built_in != m_frame_number + 1) {
                mesh->built_in = m_frame_number + 1;
                mesh->ready = false;
                any_changes = true;
                wanted.push_back(handle);
            }
        }
        if (any_changes) {
            // What moved the vertices, and the last frame's rays through these same meshes, come
            // before this.
            const VkMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask =
                    VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT |
                                 VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                 VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
            };
            vkCmdPipelineBarrier(m_recording,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                     VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                 VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1,
                                 &barrier, 0, nullptr, 0, nullptr);
        }
        std::vector<VkAccelerationStructureGeometryKHR> geometries;
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
        std::vector<core::Handle<RayMeshResource>> meshes;
        for (const core::Handle<RayMeshResource> handle : wanted) {
            const RayMeshResource* const mesh = m_ray_meshes.get(handle);
            if (mesh == nullptr) {
                continue;
            }
            const BufferResource* const vertices =
                m_buffers.get(handle_cast<BufferResource>(mesh->desc.vertices));
            const BufferResource* const indices =
                m_buffers.get(handle_cast<BufferResource>(mesh->desc.indices));
            if (vertices == nullptr || indices == nullptr) {
                continue;
            }
            geometries.push_back(ray_geometry(mesh->desc, *vertices, *indices));
            ranges.push_back({.primitiveCount = mesh->desc.index_count / 3,
                              .primitiveOffset = static_cast<std::uint32_t>(
                                  mesh->desc.first_index * sizeof(std::uint32_t))});
            meshes.push_back(handle);
        }
        if (meshes.empty()) {
            m_unbuilt_ray_meshes.clear();
            return {};
        }
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> builds;
        std::vector<VkDeviceSize> places;
        VkDeviceSize total = 0;
        for (std::size_t index = 0; index < meshes.size(); ++index) {
            builds.push_back(
                ray_mesh_build(geometries[index], m_ray_meshes.get(meshes[index])->desc.changes));
            builds.back().dstAccelerationStructure =
                m_ray_meshes.get(meshes[index])->built.structure;
            VkAccelerationStructureBuildSizesInfoKHR sizes{
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            vkGetAccelerationStructureBuildSizesKHR(
                m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &builds.back(),
                &ranges[index].primitiveCount, &sizes);
            places.push_back(total);
            total += (sizes.buildScratchSize + m_ray_scratch_alignment - 1) /
                     m_ray_scratch_alignment * m_ray_scratch_alignment;
        }
        const core::Result<AddressedBuffer> scratch =
            make_memory(total, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, m_ray_scratch_alignment, false);
        if (!scratch.has_value()) {
            // The next scene tries again.
            return scratch.error();
        }
        m_unbuilt_ray_meshes.clear();
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> range_pointers;
        for (std::size_t index = 0; index < meshes.size(); ++index) {
            builds[index].scratchData.deviceAddress = scratch.value().address + places[index];
            range_pointers.push_back(&ranges[index]);
            m_ray_meshes.get(meshes[index])->ready = true;
        }
        vkCmdBuildAccelerationStructuresKHR(m_recording, static_cast<std::uint32_t>(builds.size()),
                                            builds.data(), range_pointers.data());
        retire_memory(scratch.value());
        return {};
    }

    // Makes room for a frame's scene of `count` instances, with some to spare.
    core::Result<void> make_ray_room(FrameResources& frame, std::uint32_t count) {
        if (frame.ray_scene.structure != VK_NULL_HANDLE && count <= frame.ray_room) {
            return {};
        }
        retire_ray_structure(std::exchange(frame.ray_scene, {}));
        retire_memory(std::exchange(frame.ray_instances, {}));
        retire_memory(std::exchange(frame.ray_scratch, {}));
        retire_memory(std::exchange(frame.ray_surfaces, {}));
        const std::uint32_t room = std::max(count + count / 2, 256u);
        const VkAccelerationStructureGeometryKHR geometry = ray_scene_geometry(0);
        const VkAccelerationStructureBuildGeometryInfoKHR build = ray_scene_build(geometry);
        VkAccelerationStructureBuildSizesInfoKHR sizes{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(
            m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &room, &sizes);
        core::Result<AddressedBuffer> instances = make_memory(
            room * sizeof(VkAccelerationStructureInstanceKHR),
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 16, true);
        if (!instances.has_value()) {
            return instances.error();
        }
        frame.ray_instances = instances.value();
        core::Result<AddressedBuffer> surfaces =
            make_memory(room * sizeof(RaySurface), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 16, true);
        if (!surfaces.has_value()) {
            return surfaces.error();
        }
        frame.ray_surfaces = surfaces.value();
        const VkDescriptorBufferInfo buffer{frame.ray_surfaces.buffer, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet write{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = frame.ray_set,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &buffer,
        };
        vkUpdateDescriptorSets(m_device, 1, &write, 0, nullptr);
        core::Result<AddressedBuffer> scratch =
            make_memory(sizes.buildScratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                        m_ray_scratch_alignment, false);
        if (!scratch.has_value()) {
            return scratch.error();
        }
        frame.ray_scratch = scratch.value();
        core::Result<RayStructure> scene = make_ray_structure(
            VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, sizes.accelerationStructureSize);
        if (!scene.has_value()) {
            return scene.error();
        }
        frame.ray_scene = scene.value();
        frame.ray_scene_key = ++m_ray_scenes_made;
        frame.ray_room = room;
        return {};
    }

    [[nodiscard]] static VkAccelerationStructureGeometryKHR
    ray_scene_geometry(VkDeviceAddress instances) {
        VkAccelerationStructureGeometryKHR geometry{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
            .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
        };
        geometry.geometry.instances = VkAccelerationStructureGeometryInstancesDataKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .data = {.deviceAddress = instances},
        };
        return geometry;
    }

    [[nodiscard]] static VkAccelerationStructureBuildGeometryInfoKHR
    ray_scene_build(const VkAccelerationStructureGeometryKHR& geometry) {
        VkAccelerationStructureBuildGeometryInfoKHR build = ray_mesh_build(geometry);
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        return build;
    }

    void retire(Retired retired) {
        // The frame being recorded may use it, and isn't submitted yet.
        if (m_recording != VK_NULL_HANDLE) {
            m_frame_retired.push_back(retired);
            return;
        }
        retired.submission = m_submissions;
        m_retired.push_back(retired);
    }

    void release_retired() {
        if (m_recording == VK_NULL_HANDLE) {
            for (const Retired& retired : std::exchange(m_frame_retired, {})) {
                retire(retired);
            }
        }
        while (!m_retired.empty() && m_retired.front().submission <= m_finished_submission) {
            const Retired& retired = m_retired.front();
            vkDestroyFramebuffer(m_device, retired.framebuffer, nullptr);
            vkDestroyImageView(m_device, retired.view, nullptr);
            vkDestroyPipeline(m_device, retired.pipeline, nullptr);
            if (retired.structure != VK_NULL_HANDLE) {
                vkDestroyAccelerationStructureKHR(m_device, retired.structure, nullptr);
            }
            if (retired.image != VK_NULL_HANDLE) {
                vmaDestroyImage(m_allocator, retired.image, retired.allocation);
            } else if (retired.buffer != VK_NULL_HANDLE) {
                vmaDestroyBuffer(m_allocator, retired.buffer, retired.allocation);
            }
            if (retired.upload != VK_NULL_HANDLE) {
                vkFreeCommandBuffers(m_device, m_upload_pool, 1, &retired.upload);
            }
            m_staging_bytes -= retired.staging_bytes;
            m_retired.pop_front();
        }
    }

    // Waits for all that was submitted and shown, and destroys what was only waiting for it.
    void wait_idle() {
        // The presenter uses a queue, which nothing else may while waiting for the device.
        wait_presented(m_handed);
        vkDeviceWaitIdle(m_device);
        m_finished_submission = m_submissions;
        release_retired();
    }

    // Records some commands and runs them before any later frame, without waiting for them. They
    // may read `staging`, which is destroyed after them, or at once if this fails.
    template <typename Record>
    core::Result<void> submit_upload(Record record, const StagingBuffer* staging = nullptr) {
        VkDeviceSize staging_bytes = 0;
        if (staging != nullptr) {
            VmaAllocationInfo info{};
            vmaGetAllocationInfo(m_allocator, staging->allocation, &info);
            staging_bytes = info.size;
        }
        // Without frames nothing says how far the GPU is, so many small ones wait too.
        constexpr std::size_t k_most_retired = 4096;
        if (m_staging_bytes + staging_bytes > k_most_staging_bytes ||
            m_retired.size() > k_most_retired) {
            wait_idle();
        }
        const auto failed = [&](std::string_view what, VkResult result) {
            if (staging != nullptr) {
                vmaDestroyBuffer(m_allocator, staging->buffer, staging->allocation);
            }
            return vulkan_error(what, result);
        };

        const VkCommandBufferAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = m_upload_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkResult result = vkAllocateCommandBuffers(m_device, &allocate, &commands);
        if (result != VK_SUCCESS) {
            return failed("Allocating an upload command buffer", result);
        }

        const VkCommandBufferBeginInfo begin{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        vkBeginCommandBuffer(commands, &begin);
        record(commands);
        vkEndCommandBuffer(commands);

        const VkSubmitInfo submit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &commands,
        };
        result = vkQueueSubmit(m_queue, 1, &submit, VK_NULL_HANDLE);
        if (result != VK_SUCCESS) {
            vkFreeCommandBuffers(m_device, m_upload_pool, 1, &commands);
            return failed("Uploading to the GPU", result);
        }
        // A frame's fence, signaled after it on the same queue, tells when it is finished.
        ++m_submissions;
        m_staging_bytes += staging_bytes;
        const StagingBuffer used = staging != nullptr ? *staging : StagingBuffer{};
        m_retired.push_back(Retired{.submission = m_submissions,
                                    .buffer = used.buffer,
                                    .allocation = used.allocation,
                                    .upload = commands,
                                    .staging_bytes = staging_bytes});
        return {};
    }

    core::Result<StagingBuffer> create_staging_buffer(std::span<const std::byte> contents) {
        const VkBufferCreateInfo buffer_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = contents.size(),
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo allocation_info{
            .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        };

        StagingBuffer staging;
        VkResult result = vmaCreateBuffer(m_allocator, &buffer_info, &allocation_info,
                                          &staging.buffer, &staging.allocation, nullptr);
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating a staging buffer", result);
        }
        result = vmaCopyMemoryToAllocation(m_allocator, contents.data(), staging.allocation, 0,
                                           contents.size());
        if (result != VK_SUCCESS) {
            vmaDestroyBuffer(m_allocator, staging.buffer, staging.allocation);
            return vulkan_error("Filling a staging buffer", result);
        }
        return staging;
    }

    void destroy_texture_resource(const TextureResource& texture) {
        vkDestroyImageView(m_device, texture.view, nullptr);
        if (texture.image != VK_NULL_HANDLE) {
            vmaDestroyImage(m_allocator, texture.image, texture.allocation);
        }
    }

    [[nodiscard]] bool can_sample(VkFormat format) const {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(m_physical_device, format, &properties);
        constexpr VkFormatFeatureFlags k_needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                                  VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                                  VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        return (properties.optimalTilingFeatures & k_needed) == k_needed;
    }

    [[nodiscard]] bool can_generate_mipmaps(VkFormat format) const {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(m_physical_device, format, &properties);
        constexpr VkFormatFeatureFlags k_needed = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                                                  VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                                  VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        return (properties.optimalTilingFeatures & k_needed) == k_needed;
    }

    core::Result<TextureResource> upload_texture(const TextureDesc& desc,
                                                 std::span<const std::byte> pixels) {
        if (const auto problem = texture_problem(desc, pixels.size())) {
            return invalid(*problem);
        }
        if (!supports_texture_format(desc.format)) {
            return invalid("This device doesn't support the texture's format");
        }

        const VkFormat format = to_vulkan(desc.format);
        // Levels after `given_levels` are made on the GPU from the one before.
        const std::uint32_t given_levels = desc.mip_levels;
        std::uint32_t mip_levels = given_levels;
        if (generates_mipmaps(desc) && can_generate_mipmaps(format)) {
            mip_levels = full_mip_chain(desc.width, desc.height);
        }

        const VkImageCreateInfo image_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = {desc.width, desc.height, 1},
            .mipLevels = mip_levels,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT,
        };
        const VmaAllocationCreateInfo allocation_info{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};

        TextureResource texture;
        VkResult result = vmaCreateImage(m_allocator, &image_info, &allocation_info, &texture.image,
                                         &texture.allocation, nullptr);
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating a texture", result);
        }

        core::Result<StagingBuffer> staging = create_staging_buffer(pixels);
        if (!staging.has_value()) {
            destroy_texture_resource(texture);
            return staging.error();
        }

        const auto barrier = [&](VkCommandBuffer commands, std::uint32_t level, std::uint32_t count,
                                 VkImageLayout from, VkImageLayout to, VkAccessFlags from_access,
                                 VkAccessFlags to_access, VkPipelineStageFlags from_stage,
                                 VkPipelineStageFlags to_stage) {
            const VkImageMemoryBarrier memory_barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = from_access,
                .dstAccessMask = to_access,
                .oldLayout = from,
                .newLayout = to,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = texture.image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1},
            };
            vkCmdPipelineBarrier(commands, from_stage, to_stage, 0, 0, nullptr, 0, nullptr, 1,
                                 &memory_barrier);
        };

        // Any stage of later work may read it.
        constexpr VkPipelineStageFlags k_readers = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        const core::Result<void> uploaded = submit_upload(
            [&](VkCommandBuffer commands) {
                barrier(commands, 0, mip_levels, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

                // The given levels lie one after another in the staging buffer.
                std::vector<VkBufferImageCopy> copies;
                VkDeviceSize offset = 0;
                for (std::uint32_t level = 0; level < given_levels; ++level) {
                    const std::uint32_t width = mip_size(desc.width, level);
                    const std::uint32_t height = mip_size(desc.height, level);
                    copies.push_back(VkBufferImageCopy{
                        .bufferOffset = offset,
                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1},
                        .imageExtent = {width, height, 1},
                    });
                    offset += texture_level_bytes(desc.format, width, height);
                }
                vkCmdCopyBufferToImage(commands, staging.value().buffer, texture.image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       static_cast<std::uint32_t>(copies.size()), copies.data());
                if (given_levels > 1) {
                    barrier(commands, 0, given_levels - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, k_readers);
                }

                // Each level is made from the one before it, then becomes readable by shaders.
                auto width = static_cast<std::int32_t>(desc.width);
                auto height = static_cast<std::int32_t>(desc.height);
                for (std::uint32_t level = given_levels; level < mip_levels; ++level) {
                    barrier(commands, level - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT);

                    const std::int32_t next_width = std::max(width / 2, 1);
                    const std::int32_t next_height = std::max(height / 2, 1);
                    const VkImageBlit blit{
                        .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1},
                        .srcOffsets = {{0, 0, 0}, {width, height, 1}},
                        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1},
                        .dstOffsets = {{0, 0, 0}, {next_width, next_height, 1}},
                    };
                    vkCmdBlitImage(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                                   VK_FILTER_LINEAR);

                    barrier(commands, level - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, k_readers);

                    width = next_width;
                    height = next_height;
                }

                barrier(commands, mip_levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, k_readers);
            },
            &staging.value());
        if (!uploaded.has_value()) {
            destroy_texture_resource(texture);
            return uploaded.error();
        }

        const VkImageViewCreateInfo view{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = texture.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mip_levels, 0, 1},
        };
        result = vkCreateImageView(m_device, &view, nullptr, &texture.view);
        if (result != VK_SUCCESS) {
            destroy_texture_resource(texture);
            return vulkan_error("Creating a texture view", result);
        }
        return texture;
    }

    // A texture to draw into, waiting in the shader-read layout, which every pass into it starts
    // and ends in. A depth target can be cleared to `clear_depth` once, here.
    core::Result<TextureResource> create_render_target(const TextureDesc& desc,
                                                       std::optional<float> clear_depth) {
        if (!supports_render_target(desc.format)) {
            return invalid("This device can't draw into textures of this format");
        }
        const bool depth = is_depth(desc.format);
        const VkFormat format = vulkan_format(desc.format);
        const VkImageCreateInfo image_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = {desc.width, desc.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = static_cast<VkImageUsageFlags>(
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                       : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)),
        };
        const VmaAllocationCreateInfo allocation_info{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        TextureResource texture{.format = desc.format,
                                .extent = {desc.width, desc.height},
                                .render_target = true};
        VkResult result = vmaCreateImage(m_allocator, &image_info, &allocation_info,
                                         &texture.image, &texture.allocation, nullptr);
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating a render target", result);
        }
        const VkImageAspectFlags aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                : VK_IMAGE_ASPECT_COLOR_BIT;
        const core::Result<void> prepared = submit_upload([&](VkCommandBuffer commands) {
            const auto barrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags to_access) {
                const VkImageMemoryBarrier memory_barrier{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                    .srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED
                                         ? VkAccessFlags{0}
                                         : VkAccessFlags{VK_ACCESS_TRANSFER_WRITE_BIT},
                    .dstAccessMask = to_access,
                    .oldLayout = from,
                    .newLayout = to,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = texture.image,
                    .subresourceRange = {aspect, 0, 1, 0, 1},
                };
                // Any stage of later work may read it, or draw into it.
                vkCmdPipelineBarrier(
                    commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                    &memory_barrier);
            };
            if (clear_depth.has_value() && depth) {
                barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT);
                const VkClearDepthStencilValue value{*clear_depth, 0};
                const VkImageSubresourceRange range{aspect, 0, 1, 0, 1};
                vkCmdClearDepthStencilImage(commands, texture.image,
                                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
                barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_READ_BIT);
            } else {
                barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT);
            }
        });
        if (!prepared.has_value()) {
            destroy_texture_resource(texture);
            return prepared.error();
        }
        const VkImageViewCreateInfo view{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = texture.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange = {aspect, 0, 1, 0, 1},
        };
        result = vkCreateImageView(m_device, &view, nullptr, &texture.view);
        if (result != VK_SUCCESS) {
            destroy_texture_resource(texture);
            return vulkan_error("Creating a render target's view", result);
        }
        return texture;
    }

    // Targets wait in the shader-read layout between passes. The render pass moves them to the
    // attachment layouts and back, and its dependencies order it after earlier passes' reads and
    // writes and before later passes' reads.
    core::Result<VkRenderPass> target_pass(const TargetPassKey& key) {
        if (const auto found = m_target_passes.find(key); found != m_target_passes.end()) {
            return found->second;
        }
        std::vector<VkAttachmentDescription> attachments;
        VkAttachmentReference color_reference{};
        VkAttachmentReference depth_reference{};
        if (key.color != VK_FORMAT_UNDEFINED) {
            color_reference = {static_cast<std::uint32_t>(attachments.size()),
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            attachments.push_back(VkAttachmentDescription{
                .format = key.color,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = key.clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            });
        }
        if (key.depth != VK_FORMAT_UNDEFINED) {
            depth_reference = {static_cast<std::uint32_t>(attachments.size()),
                               VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            attachments.push_back(VkAttachmentDescription{
                .format = key.depth,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = key.clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            });
        }
        const VkSubpassDescription subpass{
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount = key.color != VK_FORMAT_UNDEFINED ? 1u : 0u,
            .pColorAttachments = key.color != VK_FORMAT_UNDEFINED ? &color_reference : nullptr,
            .pDepthStencilAttachment =
                key.depth != VK_FORMAT_UNDEFINED ? &depth_reference : nullptr,
        };
        constexpr VkPipelineStageFlags k_attachment_stages =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr VkAccessFlags k_attachment_access =
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        constexpr VkPipelineStageFlags k_shader_stages =
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        const std::array dependencies{
            VkSubpassDependency{
                .srcSubpass = VK_SUBPASS_EXTERNAL,
                .dstSubpass = 0,
                .srcStageMask = k_shader_stages | k_attachment_stages,
                .dstStageMask = k_attachment_stages,
                .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .dstAccessMask = k_attachment_access,
            },
            VkSubpassDependency{
                .srcSubpass = 0,
                .dstSubpass = VK_SUBPASS_EXTERNAL,
                .srcStageMask = k_attachment_stages,
                .dstStageMask = k_shader_stages,
                .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            },
        };
        const VkRenderPassCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .attachmentCount = static_cast<std::uint32_t>(attachments.size()),
            .pAttachments = attachments.data(),
            .subpassCount = 1,
            .pSubpasses = &subpass,
            .dependencyCount = static_cast<std::uint32_t>(dependencies.size()),
            .pDependencies = dependencies.data(),
        };
        VkRenderPass pass = VK_NULL_HANDLE;
        if (const VkResult result = vkCreateRenderPass(m_device, &info, nullptr, &pass);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a render pass for textures", result);
        }
        m_target_passes.emplace(key, pass);
        return pass;
    }

    core::Result<VkFramebuffer> target_framebuffer(const TextureResource* color,
                                                   const TextureResource* depth,
                                                   VkRenderPass pass) {
        const VkImageView color_view = color != nullptr ? color->view : VK_NULL_HANDLE;
        const VkImageView depth_view = depth != nullptr ? depth->view : VK_NULL_HANDLE;
        for (const TargetFramebuffer& target : m_target_framebuffers) {
            if (target.color == color_view && target.depth == depth_view && target.pass == pass) {
                return target.framebuffer;
            }
        }
        std::vector<VkImageView> views;
        if (color_view != VK_NULL_HANDLE) {
            views.push_back(color_view);
        }
        if (depth_view != VK_NULL_HANDLE) {
            views.push_back(depth_view);
        }
        const VkExtent2D extent = color != nullptr ? color->extent : depth->extent;
        const VkFramebufferCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = pass,
            .attachmentCount = static_cast<std::uint32_t>(views.size()),
            .pAttachments = views.data(),
            .width = extent.width,
            .height = extent.height,
            .layers = 1,
        };
        TargetFramebuffer target{.color = color_view, .depth = depth_view, .pass = pass};
        if (const VkResult result =
                vkCreateFramebuffer(m_device, &info, nullptr, &target.framebuffer);
            result != VK_SUCCESS) {
            return vulkan_error("Creating a framebuffer for textures", result);
        }
        m_target_framebuffers.push_back(target);
        return target.framebuffer;
    }

    core::Result<void> create_frame_resources() {
        for (FrameResources& frame : m_frames) {
            const VkCommandPoolCreateInfo pool_info{
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                .queueFamilyIndex = m_queue_family,
            };
            VkResult result = vkCreateCommandPool(m_device, &pool_info, nullptr, &frame.pool);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a command pool", result);
            }

            const VkCommandBufferAllocateInfo commands_info{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool = frame.pool,
                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1,
            };
            result = vkAllocateCommandBuffers(m_device, &commands_info, &frame.commands);
            if (result != VK_SUCCESS) {
                return vulkan_error("Allocating a command buffer", result);
            }

            const VkFenceCreateInfo fence_info{
                .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                .flags = VK_FENCE_CREATE_SIGNALED_BIT,
            };
            result = vkCreateFence(m_device, &fence_info, nullptr, &frame.in_flight);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a fence", result);
            }

            const VkSemaphoreCreateInfo semaphore_info{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            };
            result = vkCreateSemaphore(m_device, &semaphore_info, nullptr, &frame.image_available);
            if (result == VK_SUCCESS && m_present_queue != VK_NULL_HANDLE) {
                result =
                    vkCreateSemaphore(m_device, &semaphore_info, nullptr, &frame.second_available);
            }
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a semaphore", result);
            }

            const VkBufferCreateInfo uniform_info{
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .size = k_uniform_buffer_size,
                .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            };
            const VmaAllocationCreateInfo uniform_allocation{
                .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                         VMA_ALLOCATION_CREATE_MAPPED_BIT,
                .usage = VMA_MEMORY_USAGE_AUTO,
            };
            VmaAllocationInfo allocated{};
            result = vmaCreateBuffer(m_allocator, &uniform_info, &uniform_allocation,
                                     &frame.uniform_buffer, &frame.uniform_allocation, &allocated);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a uniform buffer", result);
            }
            frame.uniform_memory = static_cast<std::byte*>(allocated.pMappedData);

            const VkBufferCreateInfo vertex_info{
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .size = k_max_frame_vertex_bytes,
                // Also where update_texture's rows and update_buffer's vertices are copied from.
                .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            };
            result = vmaCreateBuffer(m_allocator, &vertex_info, &uniform_allocation,
                                     &frame.vertex_buffer, &frame.vertex_allocation, &allocated);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a per-frame vertex buffer", result);
            }
            frame.vertex_memory = static_cast<std::byte*>(allocated.pMappedData);

            // The last only for devices that trace rays.
            const std::array pool_sizes{
                VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                                     k_max_descriptor_sets_per_frame * 2},
                VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                     k_max_descriptor_sets_per_frame * k_texture_slots},
                VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                     k_max_descriptor_sets_per_frame * k_storage_slots},
                VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
                                     k_max_descriptor_sets_per_frame},
            };
            const VkDescriptorPoolCreateInfo descriptor_pool{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .maxSets = k_max_descriptor_sets_per_frame,
                .poolSizeCount =
                    static_cast<std::uint32_t>(pool_sizes.size()) - (m_traces_rays ? 0 : 1),
                .pPoolSizes = pool_sizes.data(),
            };
            result = vkCreateDescriptorPool(m_device, &descriptor_pool, nullptr,
                                            &frame.descriptor_pool);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a descriptor pool", result);
            }
        }
        return {};
    }

    core::Result<void> create_surface(const platform::NativeWindow& window) {
        VkResult result = VK_ERROR_INITIALIZATION_FAILED;
#if defined(VK_USE_PLATFORM_WIN32_KHR)
        if (const auto* const win32 = std::get_if<platform::Win32Window>(&window)) {
            const VkWin32SurfaceCreateInfoKHR info{
                .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                .hinstance = static_cast<HINSTANCE>(win32->instance),
                .hwnd = static_cast<HWND>(win32->window),
            };
            result = vkCreateWin32SurfaceKHR(m_instance, &info, nullptr, &m_surface);
        } else {
            return invalid("Vulkan needs a Windows window here");
        }
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
        if (const auto* const android = std::get_if<platform::AndroidWindow>(&window)) {
            const VkAndroidSurfaceCreateInfoKHR info{
                .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
                .window = static_cast<ANativeWindow*>(android->window),
            };
            result = vkCreateAndroidSurfaceKHR(m_instance, &info, nullptr, &m_surface);
        } else {
            return invalid("Vulkan needs an Android window here");
        }
#elif defined(VK_USE_PLATFORM_METAL_EXT)
        if (const auto* const metal = std::get_if<platform::MetalLayer>(&window)) {
            const VkMetalSurfaceCreateInfoEXT info{
                .sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT,
                // const before Vulkan 1.4.370's headers, and not since.
                .pLayer = static_cast<decltype(VkMetalSurfaceCreateInfoEXT::pLayer)>(metal->layer),
            };
            result = vkCreateMetalSurfaceEXT(m_instance, &info, nullptr, &m_surface);
        } else {
            return invalid("Vulkan needs a Metal layer here");
        }
#else
        (void)window;
#endif
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating a window surface", result);
        }
        return {};
    }

    core::Result<void> choose_formats() {
        std::uint32_t count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical_device, m_surface, &count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical_device, m_surface, &count, formats.data());
        if (formats.empty()) {
            return core::Error{core::ErrorCode::Unknown, "This window has no usable formats"};
        }

        const auto find_format = [&](VkFormat wanted) {
            return std::ranges::find_if(formats, [&](const VkSurfaceFormatKHR& format) {
                return format.format == wanted &&
                       format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
        };

        // Pipelines are tied to the format, so after the first surface it has to stay the same.
        if (m_render_pass != VK_NULL_HANDLE) {
            if (find_format(m_surface_format.format) == formats.end()) {
                return core::Error{core::ErrorCode::Unknown,
                                   "The new window can't use the existing image format"};
            }
            return {};
        }

        m_surface_format = formats.front();
        for (const VkFormat wanted : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
            if (const auto format = find_format(wanted); format != formats.end()) {
                m_surface_format = *format;
                break;
            }
        }

        m_depth_format = VK_FORMAT_UNDEFINED;
        for (const VkFormat candidate :
             {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D16_UNORM}) {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(m_physical_device, candidate, &properties);
            if ((properties.optimalTilingFeatures &
                 VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0) {
                m_depth_format = candidate;
                break;
            }
        }
        if (m_depth_format == VK_FORMAT_UNDEFINED) {
            return core::Error{core::ErrorCode::Unknown, "No usable depth format was found"};
        }

        return create_render_pass();
    }

    core::Result<void> create_render_pass() {
        const std::array attachments{
            VkAttachmentDescription{
                .format = m_surface_format.format,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            },
            VkAttachmentDescription{
                .format = m_depth_format,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            },
        };
        const VkAttachmentReference color_reference{
            .attachment = 0,
            .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        };
        const VkAttachmentReference depth_reference{
            .attachment = 1,
            .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        };
        const VkSubpassDescription subpass{
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount = 1,
            .pColorAttachments = &color_reference,
            .pDepthStencilAttachment = &depth_reference,
        };
        const VkSubpassDependency dependency{
            .srcSubpass = VK_SUBPASS_EXTERNAL,
            .dstSubpass = 0,
            .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
            .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        };
        const VkRenderPassCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .attachmentCount = static_cast<std::uint32_t>(attachments.size()),
            .pAttachments = attachments.data(),
            .subpassCount = 1,
            .pSubpasses = &subpass,
            .dependencyCount = 1,
            .pDependencies = &dependency,
        };
        if (const VkResult result = vkCreateRenderPass(m_device, &info, nullptr, &m_render_pass);
            result != VK_SUCCESS) {
            return vulkan_error("Creating the render pass", result);
        }
        return {};
    }

    // The size of the surface's images: its own, or the window's where the swapchain decides it.
    [[nodiscard]] VkExtent2D surface_extent(const VkSurfaceCapabilitiesKHR& capabilities) const {
        VkExtent2D extent = capabilities.currentExtent;
        if (extent.width == std::numeric_limits<std::uint32_t>::max()) {
            extent.width = std::clamp(m_requested_size.width, capabilities.minImageExtent.width,
                                      capabilities.maxImageExtent.width);
            extent.height = std::clamp(m_requested_size.height, capabilities.minImageExtent.height,
                                       capabilities.maxImageExtent.height);
        }
        return extent;
    }

    // Whether the surface has another size than the swapchain made for it. Android may tell the
    // window's new size before its surface has it, as when the phone is turned, and presenting
    // with the old size isn't an error there: the picture is stretched, and clips land elsewhere.
    // The surface is asked only while the swapchain isn't the size the window has.
    [[nodiscard]] bool swapchain_is_outgrown() const {
        if (m_swapchain == VK_NULL_HANDLE || (m_extent.width == m_requested_size.width &&
                                              m_extent.height == m_requested_size.height)) {
            return false;
        }
        VkSurfaceCapabilitiesKHR capabilities{};
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical_device, m_surface,
                                                      &capabilities) != VK_SUCCESS) {
            return false;
        }
        const VkExtent2D extent = surface_extent(capabilities);
        return extent.width != 0 && extent.height != 0 &&
               (extent.width != m_extent.width || extent.height != m_extent.height);
    }

    core::Result<void> create_swapchain() {
        if (auto result = choose_formats(); !result.has_value()) {
            return result;
        }

        VkSurfaceCapabilitiesKHR capabilities{};
        VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical_device, m_surface,
                                                                    &capabilities);
        if (result == VK_ERROR_SURFACE_LOST_KHR) {
            m_surface_lost = true;
            return {};
        }
        if (result != VK_SUCCESS) {
            return vulkan_error("Reading the window's capabilities", result);
        }

        const VkExtent2D extent = surface_extent(capabilities);
        // A minimized window has no size. The swapchain is created when it gets one again.
        if (extent.width == 0 || extent.height == 0) {
            m_needs_new_swapchain = true;
            return {};
        }

        std::uint32_t image_count =
            m_pairs ? pair_images(capabilities) : capabilities.minImageCount + 1;
        if (capabilities.maxImageCount != 0) {
            image_count = std::min(image_count, capabilities.maxImageCount);
        }

        // Asking for no rotation lets the system compositor rotate for us on Android. Rendering in
        // the display's orientation would be faster, and can be added without changing the API.
        const VkSurfaceTransformFlagBitsKHR transform =
            (capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0
                ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                : capabilities.currentTransform;

        VkCompositeAlphaFlagBitsKHR composite_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        for (const VkCompositeAlphaFlagBitsKHR candidate :
             {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
              VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
              VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
            if ((capabilities.supportedCompositeAlpha & candidate) != 0) {
                composite_alpha = candidate;
                break;
            }
        }

        const bool can_capture =
            (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
        m_can_capture = can_capture;

        const VkSwapchainKHR previous = m_swapchain;
        const std::array families{m_queue_family, m_present_family};
        const bool shared = m_pairs && m_present_family != m_queue_family;
        const VkSwapchainCreateInfoKHR info{
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = m_surface,
            .minImageCount = image_count,
            .imageFormat = m_surface_format.format,
            .imageColorSpace = m_surface_format.colorSpace,
            .imageExtent = extent,
            .imageArrayLayers = 1,
            // Copying from the images is what frame captures need, where it's supported.
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                          (can_capture ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VkImageUsageFlags{0}),
            .imageSharingMode = shared ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = shared ? 2u : 0u,
            .pQueueFamilyIndices = shared ? families.data() : nullptr,
            .preTransform = transform,
            .compositeAlpha = composite_alpha,
            // FIFO is always available, and paces the game to the display (ADR 0099).
            .presentMode = m_vsync ? VK_PRESENT_MODE_FIFO_KHR : unsynced_present_mode(),
            .clipped = VK_TRUE,
            .oldSwapchain = previous,
        };
        result = vkCreateSwapchainKHR(m_device, &info, nullptr, &m_swapchain);
        if (previous != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(m_device, previous, nullptr);
        }
        if (result == VK_ERROR_SURFACE_LOST_KHR || result == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
            m_swapchain = VK_NULL_HANDLE;
            m_surface_lost = true;
            return {};
        }
        if (result != VK_SUCCESS) {
            m_swapchain = VK_NULL_HANDLE;
            return vulkan_error("Creating the swapchain", result);
        }

        m_extent = extent;
        m_needs_new_swapchain = false;
        return create_swapchain_targets();
    }

    // The mode for frames that don't wait for the refresh: mailbox, which replaces a waiting frame
    // and doesn't tear, else immediate, which tears; FIFO where the surface has neither, as many
    // phones do. FIFO without a surface, whose modes can't be asked.
    VkPresentModeKHR unsynced_present_mode() const {
        if (m_surface == VK_NULL_HANDLE) {
            return VK_PRESENT_MODE_FIFO_KHR;
        }
        std::uint32_t count = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical_device, m_surface, &count, nullptr);
        std::vector<VkPresentModeKHR> modes(count);
        vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical_device, m_surface, &count,
                                                  modes.data());
        for (const VkPresentModeKHR wanted :
             {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR}) {
            if (std::ranges::find(modes, wanted) != modes.end()) {
                return wanted;
            }
        }
        return VK_PRESENT_MODE_FIFO_KHR;
    }

    core::Result<void> create_swapchain_targets() {
        std::uint32_t count = 0;
        vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, nullptr);
        m_images.resize(count);
        vkGetSwapchainImagesKHR(m_device, m_swapchain, &count, m_images.data());

        const VkImageCreateInfo depth_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = m_depth_format,
            .extent = {m_extent.width, m_extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
        };
        const VmaAllocationCreateInfo depth_allocation{.usage = VMA_MEMORY_USAGE_AUTO};
        VkResult result = vmaCreateImage(m_allocator, &depth_info, &depth_allocation, &m_depth_image,
                                         &m_depth_allocation, nullptr);
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating the depth image", result);
        }

        const auto make_view = [&](VkImage image, VkFormat format, VkImageAspectFlags aspect,
                                   VkImageView& view) {
            const VkImageViewCreateInfo info{
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = format,
                .subresourceRange = {aspect, 0, 1, 0, 1},
            };
            return vkCreateImageView(m_device, &info, nullptr, &view);
        };

        result = make_view(m_depth_image, m_depth_format, VK_IMAGE_ASPECT_DEPTH_BIT, m_depth_view);
        if (result != VK_SUCCESS) {
            return vulkan_error("Creating the depth view", result);
        }

        m_views.assign(count, VK_NULL_HANDLE);
        m_framebuffers.assign(count, VK_NULL_HANDLE);
        m_render_finished.assign(count, VK_NULL_HANDLE);
        for (std::uint32_t index = 0; index < count; ++index) {
            result = make_view(m_images[index], m_surface_format.format, VK_IMAGE_ASPECT_COLOR_BIT,
                               m_views[index]);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a window image view", result);
            }

            const std::array attachments{m_views[index], m_depth_view};
            const VkFramebufferCreateInfo framebuffer{
                .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                .renderPass = m_render_pass,
                .attachmentCount = static_cast<std::uint32_t>(attachments.size()),
                .pAttachments = attachments.data(),
                .width = m_extent.width,
                .height = m_extent.height,
                .layers = 1,
            };
            result = vkCreateFramebuffer(m_device, &framebuffer, nullptr, &m_framebuffers[index]);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a framebuffer", result);
            }

            const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            result = vkCreateSemaphore(m_device, &semaphore, nullptr, &m_render_finished[index]);
            if (result != VK_SUCCESS) {
                return vulkan_error("Creating a semaphore", result);
            }
        }
        return {};
    }

    void destroy_swapchain_targets() {
        for (const VkFramebuffer framebuffer : m_framebuffers) {
            vkDestroyFramebuffer(m_device, framebuffer, nullptr);
        }
        for (const VkImageView view : m_views) {
            vkDestroyImageView(m_device, view, nullptr);
        }
        for (const VkSemaphore semaphore : m_render_finished) {
            vkDestroySemaphore(m_device, semaphore, nullptr);
        }
        m_framebuffers.clear();
        m_views.clear();
        m_render_finished.clear();
        m_images.clear();

        vkDestroyImageView(m_device, m_depth_view, nullptr);
        m_depth_view = VK_NULL_HANDLE;
        if (m_depth_image != VK_NULL_HANDLE) {
            vmaDestroyImage(m_allocator, m_depth_image, m_depth_allocation);
            m_depth_image = VK_NULL_HANDLE;
            m_depth_allocation = VK_NULL_HANDLE;
        }
    }

    core::Result<void> recreate_swapchain() {
        wait_idle();
        destroy_swapchain_targets();
        return create_swapchain();
    }

    // CommandList

    bool begin_second_picture() override {
        DREAM_VERIFY(!m_in_pass, "The second picture starts between render passes");
        if (!m_presenter.joinable() || m_first_image.has_value() || !m_render_pass_ended) {
            return false;
        }
        std::uint32_t image = 0;
        const VkResult result = acquire_image(m_frames[m_frame_index].second_available, image);
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            // The frame goes on with one, and the next one starts with what went wrong.
            m_needs_new_swapchain = true;
            return false;
        }
        m_first_image = std::exchange(m_image_index, image);
        m_render_pass_ended = false;
        return true;
    }

    void begin_render_pass(const ClearColor& color) override {
        const std::array clear_values{
            VkClearValue{.color = {.float32 = {color.r, color.g, color.b, color.a}}},
            VkClearValue{.depthStencil = {1.0f, 0}},
        };
        const VkRenderPassBeginInfo info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = m_render_pass,
            .framebuffer = m_framebuffers[m_image_index],
            .renderArea = {{0, 0}, m_extent},
            .clearValueCount = static_cast<std::uint32_t>(clear_values.size()),
            .pClearValues = clear_values.data(),
        };
        vkCmdBeginRenderPass(m_recording, &info, VK_SUBPASS_CONTENTS_INLINE);
        m_in_pass = true;
        start_pass(m_extent, true, {}, {});
    }

    void begin_render_pass(const RenderTargets& targets) override {
        const TextureResource* const color =
            m_textures.get(handle_cast<TextureResource>(targets.color));
        const TextureResource* const depth =
            m_textures.get(handle_cast<TextureResource>(targets.depth));
        DREAM_VERIFY(color != nullptr || depth != nullptr, "A render pass needs a target");
        DREAM_VERIFY(color == nullptr || (color->render_target && !is_depth(color->format)),
                     "The color target must be a color render target");
        DREAM_VERIFY(depth == nullptr || (depth->render_target && is_depth(depth->format)),
                     "The depth target must be a depth render target");
        DREAM_VERIFY(color == nullptr || depth == nullptr ||
                         (color->extent.width == depth->extent.width &&
                          color->extent.height == depth->extent.height),
                     "A pass's targets must be the same size");

        const TargetPassKey key{
            .color = color != nullptr ? vulkan_format(color->format) : VK_FORMAT_UNDEFINED,
            .depth = depth != nullptr ? vulkan_format(depth->format) : VK_FORMAT_UNDEFINED,
            .clear_color = targets.clear_color.has_value(),
            .clear_depth = targets.clear_depth.has_value(),
        };
        const core::Result<VkRenderPass> pass = target_pass(key);
        const core::Result<VkFramebuffer> framebuffer =
            pass.has_value() ? target_framebuffer(color, depth, pass.value())
                             : core::Result<VkFramebuffer>(pass.error());
        DREAM_VERIFY(framebuffer.has_value(), "Could not prepare the render targets");

        std::array<VkClearValue, 2> clear_values{};
        std::uint32_t clear_count = 0;
        if (color != nullptr) {
            const ClearColor value = targets.clear_color.value_or(ClearColor{});
            clear_values[clear_count++] =
                VkClearValue{.color = {.float32 = {value.r, value.g, value.b, value.a}}};
        }
        if (depth != nullptr) {
            clear_values[clear_count++] =
                VkClearValue{.depthStencil = {targets.clear_depth.value_or(1.0f), 0}};
        }
        const VkExtent2D extent = color != nullptr ? color->extent : depth->extent;
        const VkRenderPassBeginInfo info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = pass.value(),
            .framebuffer = framebuffer.value(),
            .renderArea = {{0, 0}, extent},
            .clearValueCount = clear_count,
            .pClearValues = clear_values.data(),
        };
        vkCmdBeginRenderPass(m_recording, &info, VK_SUBPASS_CONTENTS_INLINE);
        m_in_pass = true;
        start_pass(extent, false, color != nullptr ? std::optional(color->format) : std::nullopt,
                   depth != nullptr ? std::optional(depth->format) : std::nullopt);
        m_pass_views = {color != nullptr ? color->view : VK_NULL_HANDLE,
                        depth != nullptr ? depth->view : VK_NULL_HANDLE};
    }

    void start_pass(VkExtent2D extent, bool window, std::optional<TextureFormat> color,
                    std::optional<TextureFormat> depth) {
        m_pass_extent = extent;
        m_pass_into_window = window;
        m_pass_color = color;
        m_pass_depth = depth;
        m_pass_views = {VK_NULL_HANDLE, VK_NULL_HANDLE};

        // A negative height flips Vulkan's +Y-down clip space to the engine's +Y up (ADR 0005),
        // which also leaves a texture's top row first, as on the other APIs.
        const VkViewport viewport{
            .x = 0.0f,
            .y = static_cast<float>(extent.height),
            .width = static_cast<float>(extent.width),
            .height = -static_cast<float>(extent.height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        const VkRect2D scissor{{0, 0}, extent};
        vkCmdSetViewport(m_recording, 0, 1, &viewport);
        vkCmdSetScissor(m_recording, 0, 1, &scissor);
        m_bound_textures = {};
        m_bound_texture_keys = {};
        m_descriptors_dirty = true;
    }

    void update_texture(TextureHandle handle, std::uint32_t first_row,
                        std::span<const std::byte> rows) override {
        DREAM_VERIFY(!m_in_pass, "Textures are updated between render passes");
        TextureResource* const texture = m_textures.get(handle_cast<TextureResource>(handle));
        DREAM_VERIFY(texture != nullptr && texture->dynamic, "Updating a texture that isn't dynamic");
        const std::size_t row_bytes = texture_level_bytes(texture->format, texture->extent.width, 1);
        const std::size_t row_count = rows.size() / row_bytes;
        DREAM_VERIFY(row_count * row_bytes == rows.size() &&
                         first_row + row_count <= texture->extent.height,
                     "update_texture takes whole rows within the texture");
        if (row_count == 0) {
            return;
        }

        // Through this frame's vertex memory, at an offset the copy accepts: a whole texel.
        FrameResources& frame = m_frames[m_frame_index];
        const std::size_t texel = texture_level_bytes(texture->format, 1, 1);
        const VkDeviceSize offset = (frame.vertex_used + texel - 1) / texel * texel;
        if (offset + rows.size() > k_max_frame_vertex_bytes) {
            DREAM_LOG_WARNING("The frame's vertex memory is used up, so a texture isn't updated");
            return;
        }
        std::memcpy(frame.vertex_memory + offset, rows.data(), rows.size());
        vmaFlushAllocation(m_allocator, frame.vertex_allocation, offset, rows.size());
        frame.vertex_used = offset + rows.size();

        const auto barrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags from_access,
                                 VkAccessFlags to_access, VkPipelineStageFlags from_stage,
                                 VkPipelineStageFlags to_stage) {
            const VkImageMemoryBarrier memory_barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = from_access,
                .dstAccessMask = to_access,
                .oldLayout = from,
                .newLayout = to,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = texture->image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
            vkCmdPipelineBarrier(m_recording, from_stage, to_stage, 0, 0, nullptr, 0, nullptr, 1,
                                 &memory_barrier);
        };
        constexpr VkPipelineStageFlags k_shaders =
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        // Earlier draws finish reading it before the copy, and later ones read the new rows.
        barrier(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, k_shaders,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkBufferImageCopy copy{
            .bufferOffset = offset,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {0, static_cast<std::int32_t>(first_row), 0},
            .imageExtent = {texture->extent.width, static_cast<std::uint32_t>(row_count), 1},
        };
        vkCmdCopyBufferToImage(m_recording, frame.vertex_buffer, texture->image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, k_shaders);
    }

    bool build_ray_scene(std::span<const RayInstance> instances) override {
        DREAM_VERIFY(!m_in_pass, "Ray scenes are built between render passes");
        if (!m_traces_rays) {
            return false;
        }
        DREAM_PROFILE_ZONE("Build the ray scene");
        m_ray_scene_bound = false;
        m_descriptors_dirty = true;
        FrameResources& frame = m_frames[m_frame_index];
        core::Result<void> made = build_ray_meshes(instances);
        if (made.has_value()) {
            made = make_ray_room(frame, static_cast<std::uint32_t>(instances.size()));
        }
        if (!made.has_value()) {
            if (!m_warned_rays) {
                DREAM_LOG_WARNING("No rays this frame: {}", made.error().message);
                m_warned_rays = true;
            }
            return false;
        }
        m_ray_texture_places.clear();
        m_ray_texture_writes.clear();
        std::uint32_t count = 0;
        for (const RayInstance& instance : instances) {
            const RayMeshResource* const mesh =
                m_ray_meshes.get(handle_cast<RayMeshResource>(instance.mesh));
            if (mesh == nullptr || !mesh->ready) {
                continue;
            }
            const BufferResource* const vertices =
                m_buffers.get(handle_cast<BufferResource>(mesh->desc.vertices));
            const BufferResource* const indices =
                m_buffers.get(handle_cast<BufferResource>(mesh->desc.indices));
            if (vertices == nullptr || indices == nullptr) {
                continue;
            }
            RaySurface surface{
                .vertices = address_of(vertices->buffer),
                .indices = address_of(indices->buffer) +
                           VkDeviceSize{mesh->desc.first_index} * sizeof(std::uint32_t),
                .stride = mesh->desc.vertex_stride / static_cast<std::uint32_t>(sizeof(float)),
                .values = instance.values,
            };
            for (std::size_t at = 0; at < surface.textures.size(); ++at) {
                surface.textures[at] = ray_texture_place(instance.textures[at]);
            }
            std::memcpy(frame.ray_surfaces.mapped + count * sizeof(surface), &surface,
                        sizeof(surface));
            VkAccelerationStructureInstanceKHR written{
                .mask = instance.mask,
                .flags = static_cast<VkGeometryInstanceFlagsKHR>(
                    VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                    (instance.has_holes ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : 0)),
                .accelerationStructureReference = mesh->built.address,
            };
            static_assert(sizeof(written.transform) == sizeof(instance.to_world));
            std::memcpy(&written.transform, instance.to_world.data(), sizeof(written.transform));
            std::memcpy(frame.ray_instances.mapped + count * sizeof(written), &written,
                        sizeof(written));
            ++count;
        }
        vmaFlushAllocation(m_allocator, frame.ray_instances.allocation, 0, VK_WHOLE_SIZE);
        vmaFlushAllocation(m_allocator, frame.ray_surfaces.allocation, 0, VK_WHOLE_SIZE);
        write_ray_textures(frame);

        // The meshes are whole before the scene is built from them, and it before rays go through.
        const auto wait = [&](VkPipelineStageFlags until) {
            const VkMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                .dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR,
            };
            vkCmdPipelineBarrier(m_recording,
                                 VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, until, 0,
                                 1, &barrier, 0, nullptr, 0, nullptr);
        };
        wait(VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR);
        const VkAccelerationStructureGeometryKHR geometry =
            ray_scene_geometry(frame.ray_instances.address);
        VkAccelerationStructureBuildGeometryInfoKHR build = ray_scene_build(geometry);
        build.dstAccelerationStructure = frame.ray_scene.structure;
        build.scratchData.deviceAddress = frame.ray_scratch.address;
        const VkAccelerationStructureBuildRangeInfoKHR range{.primitiveCount = count};
        const VkAccelerationStructureBuildRangeInfoKHR* const ranges = &range;
        vkCmdBuildAccelerationStructuresKHR(m_recording, 1, &build, &ranges);
        wait(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        m_ray_scene_bound = true;
        return true;
    }

    bool update_buffer(BufferHandle handle, std::span<const std::byte> contents) override {
        DREAM_VERIFY(!m_in_pass, "Buffers are updated between render passes");
        const BufferResource* const buffer = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(buffer != nullptr && buffer->dynamic_size == contents.size(),
                     "update_buffer replaces all of a dynamic buffer");
        // Through this frame's vertex memory.
        FrameResources& frame = m_frames[m_frame_index];
        const VkDeviceSize offset = (frame.vertex_used + 3) / 4 * 4;
        if (offset + contents.size() > k_max_frame_vertex_bytes) {
            return false;
        }
        std::memcpy(frame.vertex_memory + offset, contents.data(), contents.size());
        vmaFlushAllocation(m_allocator, frame.vertex_allocation, offset, contents.size());
        frame.vertex_used = offset + contents.size();

        const auto barrier = [&](VkAccessFlags from_access, VkAccessFlags to_access,
                                 VkPipelineStageFlags from_stage, VkPipelineStageFlags to_stage) {
            const VkBufferMemoryBarrier memory_barrier{
                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask = from_access,
                .dstAccessMask = to_access,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = buffer->buffer,
                .size = VK_WHOLE_SIZE,
            };
            vkCmdPipelineBarrier(m_recording, from_stage, to_stage, 0, 0, nullptr, 1,
                                 &memory_barrier, 0, nullptr);
        };
        // Earlier draws finish reading it before the copy, and later ones read the new vertices.
        // With ray tracing, compute shaders read them too (ADR 0202).
        const VkAccessFlags read = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                                   (m_traces_rays ? VK_ACCESS_SHADER_READ_BIT : VkAccessFlags{0});
        const VkPipelineStageFlags readers =
            VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
            (m_traces_rays ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VkPipelineStageFlags{0});
        barrier(read, VK_ACCESS_TRANSFER_WRITE_BIT, readers, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkBufferCopy region{.srcOffset = offset, .size = contents.size()};
        vkCmdCopyBuffer(m_recording, frame.vertex_buffer, buffer->buffer, 1, &region);
        barrier(VK_ACCESS_TRANSFER_WRITE_BIT, read, VK_PIPELINE_STAGE_TRANSFER_BIT, readers);
        return true;
    }

    void end_render_pass() override {
        m_in_pass = false;
        vkCmdEndRenderPass(m_recording);
        if (m_pass_into_window) {
            m_render_pass_ended = true;
        }
        m_pass_views = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    }

    void bind_pipeline(PipelineHandle handle) override {
        const PipelineResource* const resource =
            m_pipelines.get(handle_cast<PipelineResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding a pipeline that doesn't exist");
        DREAM_VERIFY(!resource->compute, "A compute pipeline is run with dispatch, not bound");
        DREAM_VERIFY(resource->color_target == m_pass_color &&
                         resource->depth_target == m_pass_depth,
                     "The pipeline was made for other render targets than this pass has");
        vkCmdBindPipeline(m_recording, VK_PIPELINE_BIND_POINT_GRAPHICS, resource->pipeline);
        if (resource->fragment_reads_storage) {
            m_storage_fragment_frame = m_frame_number;
        }
    }

    void bind_vertex_buffer(BufferHandle handle) override {
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding a buffer that doesn't exist");
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(m_recording, 0, 1, &resource->buffer, &offset);
    }

    void bind_index_buffer(BufferHandle handle, IndexFormat format) override {
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding a buffer that doesn't exist");
        vkCmdBindIndexBuffer(m_recording, resource->buffer, 0,
                             format == IndexFormat::UInt16 ? VK_INDEX_TYPE_UINT16
                                                           : VK_INDEX_TYPE_UINT32);
    }

    void push_constants(std::span<const std::byte> data) override {
        DREAM_VERIFY(data.size() <= k_max_push_constant_size, "Too many push constants");
        vkCmdPushConstants(m_recording, m_pipeline_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           static_cast<std::uint32_t>(data.size()), data.data());
    }

    void set_uniforms(std::span<const std::byte> data) override {
        DREAM_VERIFY(data.size() <= k_max_uniform_size, "Too many uniforms");

        FrameResources& frame = m_frames[m_frame_index];
        const VkDeviceSize remainder = frame.uniform_used % m_uniform_alignment;
        const VkDeviceSize offset =
            remainder == 0 ? frame.uniform_used : frame.uniform_used + m_uniform_alignment - remainder;
        DREAM_VERIFY(offset + k_max_uniform_size <= k_uniform_buffer_size,
                     "Too many set_uniforms calls in one frame");

        std::memcpy(frame.uniform_memory + offset, data.data(), data.size());
        vmaFlushAllocation(m_allocator, frame.uniform_allocation, offset, data.size());

        frame.uniform_used = offset + k_max_uniform_size;
        m_uniform_offset = static_cast<std::uint32_t>(offset);
        m_descriptors_dirty = true;
    }

    void set_draw_uniforms(std::span<const std::byte> data) override {
        DREAM_VERIFY(data.size() <= k_max_draw_uniform_size, "Too many per-draw uniforms");

        // The descriptor covers k_max_draw_uniform_size bytes from the offset, which must stay in
        // the buffer, though only what was given is written.
        FrameResources& frame = m_frames[m_frame_index];
        const VkDeviceSize remainder = frame.uniform_used % m_uniform_alignment;
        const VkDeviceSize offset =
            remainder == 0 ? frame.uniform_used : frame.uniform_used + m_uniform_alignment - remainder;
        DREAM_VERIFY(offset + k_max_draw_uniform_size <= k_uniform_buffer_size,
                     "Too many set_draw_uniforms calls in one frame");

        std::memcpy(frame.uniform_memory + offset, data.data(), data.size());
        vmaFlushAllocation(m_allocator, frame.uniform_allocation, offset, data.size());

        frame.uniform_used = offset + std::max<VkDeviceSize>(data.size(), 1);
        m_draw_uniform_offset = static_cast<std::uint32_t>(offset);
        m_descriptors_dirty = true;
    }

    void bind_texture(std::uint32_t slot, TextureHandle handle) override {
        DREAM_VERIFY(slot < k_texture_slots, "There is no such texture slot");
        m_bound_depth[slot] = false;
        if (!handle.is_valid()) {
            m_bound_textures[slot] = VK_NULL_HANDLE;
            m_bound_texture_keys[slot] = 0;
        } else {
            const TextureResource* const resource =
                m_textures.get(handle_cast<TextureResource>(handle));
            DREAM_VERIFY(resource != nullptr, "Binding a texture that doesn't exist");
            DREAM_VERIFY(slot_takes(slot, is_depth(resource->format)),
                         "Only the shadow slot and the depth read slot take depth textures, and "
                         "the shadow slot only those");
            DREAM_VERIFY(resource->view != m_pass_views[0] && resource->view != m_pass_views[1],
                         "A pass can't read the textures it draws into");
            m_bound_textures[slot] = resource->view;
            m_bound_texture_keys[slot] = (std::uint64_t{handle.index} << 32) | handle.generation;
            m_bound_depth[slot] = is_depth(resource->format) && slot != k_shadow_slot;
        }
        m_descriptors_dirty = true;
    }

    // Binds the current uniforms, textures and storage buffers, if any changed since the last draw,
    // for drawing or, with VK_PIPELINE_BIND_POINT_COMPUTE, a dispatch.
    void flush_descriptors(VkPipelineBindPoint bind_point = VK_PIPELINE_BIND_POINT_GRAPHICS) {
        if (!m_descriptors_dirty) {
            return;
        }
        m_descriptors_dirty = false;

        FrameResources& frame = m_frames[m_frame_index];
        TextureSlotsKey key = m_bound_texture_keys;
        std::copy(m_bound_storage_keys.begin(), m_bound_storage_keys.end(),
                  key.begin() + k_texture_slots);
        key.back() = m_ray_scene_bound ? frame.ray_scene_key : 0;
        FrameResources::CachedSet& cached = frame.descriptor_sets[key];
        VkDescriptorSet& set = cached.set;
        if (cached.made_after_reset != frame.pool_resets || set == VK_NULL_HANDLE) {
            cached.made_after_reset = frame.pool_resets;
            const VkDescriptorSetAllocateInfo allocate{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = frame.descriptor_pool,
                .descriptorSetCount = 1,
                .pSetLayouts = &m_descriptor_layout,
            };
            DREAM_VERIFY(vkAllocateDescriptorSets(m_device, &allocate, &set) == VK_SUCCESS,
                         "Too many different textures in one frame");

            const VkDescriptorBufferInfo buffer{frame.uniform_buffer, 0, k_max_uniform_size};
            const VkDescriptorBufferInfo draw_buffer{frame.uniform_buffer, 0,
                                                     k_max_draw_uniform_size};
            std::array<VkDescriptorImageInfo, k_texture_slots> images{};
            for (std::uint32_t slot = 0; slot < k_texture_slots; ++slot) {
                const VkImageView fallback = slot == k_shadow_slot ? m_far_depth_texture.view
                                                                   : m_white_texture.view;
                images[slot] = VkDescriptorImageInfo{
                    m_bound_depth[slot] ? m_depth_read_sampler : m_samplers[slot],
                    m_bound_textures[slot] != VK_NULL_HANDLE ? m_bound_textures[slot] : fallback,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                };
            }
            std::array<VkDescriptorBufferInfo, k_storage_slots> storage{};
            for (std::uint32_t slot = 0; slot < k_storage_slots; ++slot) {
                storage[slot] = VkDescriptorBufferInfo{
                    m_bound_storage[slot] != VK_NULL_HANDLE ? m_bound_storage[slot]
                                                            : m_placeholder_storage.buffer,
                    0, VK_WHOLE_SIZE};
            }
            std::array<VkWriteDescriptorSet, 3 + k_texture_slots + k_storage_slots> writes{};
            writes[0] = VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = set,
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                .pBufferInfo = &buffer,
            };
            for (std::uint32_t slot = 0; slot < k_texture_slots; ++slot) {
                writes[1 + slot] = VkWriteDescriptorSet{
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = set,
                    .dstBinding = texture_binding(slot),
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    .pImageInfo = &images[slot],
                };
            }
            writes[1 + k_texture_slots] = VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = set,
                .dstBinding = k_draw_uniform_binding,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                .pBufferInfo = &draw_buffer,
            };
            for (std::uint32_t slot = 0; slot < k_storage_slots; ++slot) {
                writes[2 + k_texture_slots + slot] = VkWriteDescriptorSet{
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = set,
                    .dstBinding = storage_binding(slot),
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                    .pBufferInfo = &storage[slot],
                };
            }
            // Left unwritten without a scene, which is fine for shaders that trace no rays.
            const VkWriteDescriptorSetAccelerationStructureKHR rays{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
                .accelerationStructureCount = 1,
                .pAccelerationStructures = &frame.ray_scene.structure,
            };
            writes.back() = VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = &rays,
                .dstSet = set,
                .dstBinding = k_ray_scene_binding,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
            };
            vkUpdateDescriptorSets(
                m_device, static_cast<std::uint32_t>(writes.size()) - (m_ray_scene_bound ? 0 : 1),
                writes.data(), 0, nullptr);
        }

        // Dynamic offsets go in binding order: the frame's block, then the per-draw one.
        const std::array<std::uint32_t, 2> offsets{m_uniform_offset, m_draw_uniform_offset};
        const std::array sets{set, frame.ray_set};
        vkCmdBindDescriptorSets(m_recording, bind_point, m_pipeline_layout, 0,
                                m_ray_scene_bound ? 2 : 1, sets.data(),
                                static_cast<std::uint32_t>(offsets.size()), offsets.data());
    }

    void bind_storage_buffer(std::uint32_t slot, BufferHandle handle) override {
        DREAM_VERIFY(slot < k_storage_slots, "There is no such storage slot");
        if (!handle.is_valid()) {
            m_bound_storage[slot] = VK_NULL_HANDLE;
            m_bound_storage_keys[slot] = 0;
        } else {
            const BufferResource* const resource =
                m_buffers.get(handle_cast<BufferResource>(handle));
            DREAM_VERIFY(resource != nullptr, "Binding a buffer that doesn't exist");
            m_bound_storage[slot] = resource->buffer;
            m_bound_storage_keys[slot] = (std::uint64_t{handle.index} << 32) | handle.generation;
        }
        m_descriptors_dirty = true;
    }

    void dispatch(PipelineHandle handle, std::array<std::uint32_t, 3> groups) override {
        DREAM_VERIFY(!m_in_pass, "Dispatching inside a render pass");
        const PipelineResource* const resource =
            m_pipelines.get(handle_cast<PipelineResource>(handle));
        DREAM_VERIFY(resource != nullptr && resource->compute,
                     "Dispatching a pipeline that isn't a compute pipeline");
        // Waits for earlier draws and dispatches that read or wrote what this one writes, runs it,
        // and makes later ones wait for what it wrote (ADR 0064).
        const auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags from_access,
                                 VkPipelineStageFlags to, VkAccessFlags to_access) {
            const VkMemoryBarrier memory{
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = from_access,
                .dstAccessMask = to_access,
            };
            vkCmdPipelineBarrier(m_recording, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
        };
        constexpr VkPipelineStageFlags k_shaders = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        // Fragment shaders only if one that reads storage buffers may still be running: waiting
        // for every fragment shader would wait for the last frame's drawing, which a tile-based
        // GPU, such as a Mali, overlaps with this frame's dispatches and vertices (ADR 0079).
        const bool fragments_read =
            m_storage_fragment_frame.has_value() &&
            m_frame_number - *m_storage_fragment_frame < k_frames_in_flight;
        // Draws may read storage buffers as instances too, before their vertex shaders (ADR 0080),
        // and what to draw before that (ADR 0190).
        barrier(VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                    mesh_stages() |
                    (fragments_read ? k_shaders
                                    : VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT),
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindPipeline(m_recording, VK_PIPELINE_BIND_POINT_COMPUTE, resource->pipeline);
        m_descriptors_dirty = true;
        flush_descriptors(VK_PIPELINE_BIND_POINT_COMPUTE);
        vkCmdDispatch(m_recording, groups[0], groups[1], groups[2]);
        barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                k_shaders | mesh_stages() | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                    VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
        // The next draw binds the descriptors for drawing again.
        m_descriptors_dirty = true;
    }

    void draw_indexed(std::uint32_t index_count) override {
        draw_indexed_range(0, index_count);
    }

    void draw_indexed_range(std::uint32_t first_index, std::uint32_t index_count) override {
        flush_descriptors();
        vkCmdDrawIndexed(m_recording, index_count, 1, first_index, 0, 0);
    }

    // Copies data into this frame's vertex memory, four-byte aligned. Returns the offset, or nothing
    // if it doesn't fit.
    std::optional<VkDeviceSize> copy_to_frame(std::span<const std::byte> data) {
        FrameResources& frame = m_frames[m_frame_index];
        const VkDeviceSize offset = (frame.vertex_used + 3) & ~VkDeviceSize{3};
        if (offset + data.size() > k_max_frame_vertex_bytes) {
            return std::nullopt;
        }
        std::memcpy(frame.vertex_memory + offset, data.data(), data.size());
        vmaFlushAllocation(m_allocator, frame.vertex_allocation, offset, data.size());
        frame.vertex_used = offset + data.size();
        return offset;
    }

    bool bind_frame_geometry(std::span<const std::byte> vertices,
                             std::span<const std::uint32_t> indices) override {
        FrameResources& frame = m_frames[m_frame_index];
        const VkDeviceSize start = frame.vertex_used;
        const std::optional<VkDeviceSize> vertex_offset = copy_to_frame(vertices);
        const std::optional<VkDeviceSize> index_offset =
            vertex_offset.has_value() ? copy_to_frame(std::as_bytes(indices)) : std::nullopt;
        if (!index_offset.has_value()) {
            frame.vertex_used = start;
            return false;
        }
        vkCmdBindVertexBuffers(m_recording, 0, 1, &frame.vertex_buffer, &*vertex_offset);
        vkCmdBindIndexBuffer(m_recording, frame.vertex_buffer, *index_offset, VK_INDEX_TYPE_UINT32);
        return true;
    }

    bool bind_instances(std::span<const std::byte> instances) override {
        const std::optional<VkDeviceSize> offset = copy_to_frame(instances);
        if (!offset.has_value()) {
            return false;
        }
        vkCmdBindVertexBuffers(m_recording, 1, 1, &m_frames[m_frame_index].vertex_buffer, &*offset);
        return true;
    }

    void bind_instance_buffer(BufferHandle handle, std::uint64_t offset) override {
        const BufferResource* const resource = m_buffers.get(handle_cast<BufferResource>(handle));
        DREAM_VERIFY(resource != nullptr, "Binding instances from a buffer that doesn't exist");
        DREAM_VERIFY(offset % k_storage_element_size == 0,
                     "Instances start at a multiple of 16 bytes");
        const VkDeviceSize start = offset;
        vkCmdBindVertexBuffers(m_recording, 1, 1, &resource->buffer, &start);
    }

    void draw_indexed_instanced(std::uint32_t first_index, std::uint32_t index_count,
                                std::uint32_t instance_count) override {
        flush_descriptors();
        vkCmdDrawIndexed(m_recording, index_count, instance_count, first_index, 0, 0);
    }

    void draw_mesh_tasks(std::uint32_t groups) override {
        if (!m_draws_meshes || groups == 0) {
            return;
        }
        flush_descriptors();
        vkCmdDrawMeshTasksEXT(m_recording, groups, 1, 1);
    }

    // Where shaders that take the place of vertex shaders run, if the graphics card has them.
    [[nodiscard]] VkPipelineStageFlags mesh_stages() const {
        return m_draws_meshes
                   ? VK_PIPELINE_STAGE_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT
                   : VkPipelineStageFlags{0};
    }

    void draw_indexed_indirect(BufferHandle arguments, std::uint64_t offset) override {
        const BufferResource* const resource =
            m_buffers.get(handle_cast<BufferResource>(arguments));
        DREAM_VERIFY(resource != nullptr, "Drawing what a buffer that doesn't exist says");
        DREAM_VERIFY(offset % k_storage_element_size == 0,
                     "What to draw starts at a multiple of 16 bytes");
        flush_descriptors();
        vkCmdDrawIndexedIndirect(m_recording, resource->buffer, offset, 1,
                                 sizeof(DrawIndexedArguments));
    }

    void set_scissor(std::optional<ScissorRect> rect) override {
        const VkExtent2D extent = m_pass_extent;
        VkRect2D scissor{{0, 0}, extent};
        if (rect.has_value()) {
            // Clamped to the surface, which Vulkan requires.
            const std::int64_t left = std::clamp<std::int64_t>(rect->x, 0, extent.width);
            const std::int64_t top = std::clamp<std::int64_t>(rect->y, 0, extent.height);
            const std::int64_t right =
                std::clamp<std::int64_t>(std::int64_t{rect->x} + rect->width, left, extent.width);
            const std::int64_t bottom = std::clamp<std::int64_t>(
                std::int64_t{rect->y} + rect->height, top, extent.height);
            scissor = VkRect2D{{static_cast<std::int32_t>(left), static_cast<std::int32_t>(top)},
                               {static_cast<std::uint32_t>(right - left),
                                static_cast<std::uint32_t>(bottom - top)}};
        }
        vkCmdSetScissor(m_recording, 0, 1, &scissor);
    }

    bool draw_vertices(std::span<const std::byte> vertices, std::uint32_t vertex_count) override {
        DREAM_VERIFY(vertex_count == 0 || vertices.size() % vertex_count == 0,
                     "The vertex data doesn't divide into vertex_count vertices");
        if (vertex_count == 0) {
            return true;
        }

        const std::optional<VkDeviceSize> offset = copy_to_frame(vertices);
        if (!offset.has_value()) {
            return false;
        }
        flush_descriptors();
        vkCmdBindVertexBuffers(m_recording, 0, 1, &m_frames[m_frame_index].vertex_buffer, &*offset);
        vkCmdDraw(m_recording, vertex_count, 1, 0, 0);
        return true;
    }

    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
    VkPhysicalDevice m_physical_device = VK_NULL_HANDLE;
    std::string m_gpu_name;
    DeviceFeatures m_features;
    bool m_draws_meshes = false;
    // Whether the project asks for ray tracing, and the device does it (ADR 0200).
    bool m_wants_rays = false;
    bool m_traces_rays = false;
    bool m_warned_rays = false;
    VkDeviceSize m_ray_scratch_alignment = 1;
    std::vector<core::Handle<RayMeshResource>> m_unbuilt_ray_meshes;
    std::uint64_t m_ray_scenes_made = 0;
    // What shaders read of what rays hit (ADR 0202), and the scene being made's textures: where
    // each is, and those in order, each by its handle.
    std::uint32_t m_ray_texture_room = 0;
    VkDescriptorSetLayout m_ray_layout = VK_NULL_HANDLE;
    VkDescriptorPool m_ray_pool = VK_NULL_HANDLE;
    std::map<std::uint64_t, std::uint32_t> m_ray_texture_places;
    std::vector<std::pair<std::uint64_t, VkImageView>> m_ray_texture_writes;
    // Whether the frame being recorded has a ray scene.
    bool m_ray_scene_bound = false;
    // Null until use_pipeline_cache, and then no pipelines are kept (ADR 0168).
    VkPipelineCache m_pipeline_cache = VK_NULL_HANDLE;
    // Whether the device turned on BC or ASTC textures.
    bool m_has_bc = false;
    bool m_has_astc = false;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_queue = VK_NULL_HANDLE;
    std::uint32_t m_queue_family = 0;

    // Frames of two pictures (ADR 0204): the queue that shows them, where there is one, and whether
    // the window takes them, frames may have them and the game asked for them.
    bool m_wants_pairs = false;
    VkQueue m_present_queue = VK_NULL_HANDLE;
    std::uint32_t m_present_family = 0;
    bool m_surface_takes_pairs = true;
    bool m_pairs_asked = false;
    bool m_pairs = false;
    // The image of this frame's first picture, once its second has begun in m_image_index.
    std::optional<std::uint32_t> m_first_image;
    // Shows every frame while m_pairs. It and the frames' thread share the swapchain under the one
    // mutex, and the rest here under the other.
    std::thread m_presenter;
    std::mutex m_swapchain_mutex;
    std::mutex m_handed_mutex;
    std::condition_variable m_handed_changed;
    std::deque<HandedFrame> m_to_show;
    std::uint64_t m_handed = 0;
    std::uint64_t m_shown = 0;
    VkResult m_show_result = VK_SUCCESS;
    bool m_presenter_stops = false;
    VmaAllocator m_allocator = VK_NULL_HANDLE;
    std::uint32_t m_memory_query_index = 0;
    VkDescriptorSetLayout m_descriptor_layout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
    VkRenderPass m_render_pass = VK_NULL_HANDLE;
    std::array<VkSampler, k_texture_slots> m_samplers{};
    VkSampler m_depth_read_sampler = VK_NULL_HANDLE;
    // Which slots hold depth outside the shadow slot, read with m_depth_read_sampler.
    std::array<bool, k_texture_slots> m_bound_depth{};
    std::map<TargetPassKey, VkRenderPass> m_target_passes;
    std::vector<TargetFramebuffer> m_target_framebuffers;
    VkCommandPool m_upload_pool = VK_NULL_HANDLE;
    VkDeviceSize m_uniform_alignment = 1;
    VkQueryPool m_timestamps = VK_NULL_HANDLE;
    std::uint64_t m_timestamp_mask = 0;
    float m_timestamp_period_ns = 0.0f;
    std::deque<double> m_gpu_frame_seconds;
    TextureResource m_white_texture;
    TextureResource m_far_depth_texture;

    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkSurfaceFormatKHR m_surface_format{};
    VkFormat m_depth_format = VK_FORMAT_UNDEFINED;
    // What TextureFormat::Depth32Float textures are made in, and whether this GPU filters
    // comparisons of it (ADR 0081).
    VkFormat m_depth_texture_format = VK_FORMAT_D32_SFLOAT;
    bool m_depth_texture_filtered = false;
    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    VkExtent2D m_extent{};
    std::optional<CapturedFrame> m_captured;
    bool m_can_capture = false;
    bool m_capture_requested = false;
    bool m_render_pass_ended = false;
    platform::SurfaceSize m_requested_size;
    bool m_needs_new_swapchain = false;
    // Whether frames wait for the display's refresh (ADR 0099).
    bool m_vsync = true;
    bool m_surface_lost = false;

    std::vector<VkImage> m_images;
    std::vector<VkImageView> m_views;
    std::vector<VkFramebuffer> m_framebuffers;
    std::vector<VkSemaphore> m_render_finished;
    VkImage m_depth_image = VK_NULL_HANDLE;
    VmaAllocation m_depth_allocation = VK_NULL_HANDLE;
    VkImageView m_depth_view = VK_NULL_HANDLE;

    std::array<FrameResources, k_frames_in_flight> m_frames{};
    std::uint32_t m_frame_index = 0;
    // Frames begun, and the last in which a pipeline whose fragment shader reads storage buffers was
    // bound, so dispatches wait for fragment shaders only while one may be running (ADR 0079).
    std::uint64_t m_frame_number = 0;
    // Submissions of frames and uploads, in order, and the last that has finished on the GPU, as
    // far as is known. What waits for one is in the order it was retired.
    std::uint64_t m_submissions = 0;
    std::uint64_t m_finished_submission = 0;
    std::deque<Retired> m_retired;
    std::vector<Retired> m_frame_retired;
    VkDeviceSize m_staging_bytes = 0;
    std::optional<std::uint64_t> m_storage_fragment_frame;
    std::uint32_t m_image_index = 0;
    VkCommandBuffer m_recording = VK_NULL_HANDLE;
    std::uint32_t m_uniform_offset = 0;
    std::uint32_t m_draw_uniform_offset = 0;
    // Between begin_render_pass and end_render_pass, where textures can't be updated.
    bool m_in_pass = false;
    std::array<VkImageView, k_texture_slots> m_bound_textures{};
    TextureSlotsKey m_bound_texture_keys{};
    // The storage buffers bound for draws and dispatches, which last the whole frame (ADR 0064),
    // and what stands in for an unbound one.
    std::array<VkBuffer, k_storage_slots> m_bound_storage{};
    std::array<std::uint64_t, k_storage_slots> m_bound_storage_keys{};
    BufferResource m_placeholder_storage;
    bool m_descriptors_dirty = false;
    VkExtent2D m_pass_extent{};
    bool m_pass_into_window = false;
    std::optional<TextureFormat> m_pass_color;
    std::optional<TextureFormat> m_pass_depth;
    std::array<VkImageView, 2> m_pass_views{};

    core::HandlePool<TextureResource> m_textures;
    core::HandlePool<BufferResource> m_buffers;
    core::HandlePool<ShaderResource> m_shaders;
    core::HandlePool<PipelineResource> m_pipelines;
    core::HandlePool<RayMeshResource> m_ray_meshes;
};

core::Result<std::unique_ptr<Device>> create(const core::Config& config) {
    auto device = std::make_unique<VulkanDevice>();
    if (core::Result<void> result = device->initialize(config); !result.has_value()) {
        return result.error();
    }
    return std::unique_ptr<Device>{std::move(device)};
}

} // namespace

[[nodiscard]] core::Result<void> register_rhi_vulkan(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Device>{.name = "vulkan", .create = &create});
}

} // namespace dream::modules
