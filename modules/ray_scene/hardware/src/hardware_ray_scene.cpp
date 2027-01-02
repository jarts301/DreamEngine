// A ray scene on the graphics card (ADR 0200). Each range of indices is built once, at the first
// frame that has it, and kept while frames do. Every frame says where they all are.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/ray_scene/ray_scene.h"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
namespace {

using namespace ray_scene;

// For how many frames one that no frame has is kept, such as of a room behind a door.
constexpr std::uint64_t k_frames_kept = 120;
// The most solids in a scene. Those after them are left out.
constexpr std::size_t k_most_solids = 65536;

struct Key {
    rhi::BufferHandle vertices;
    rhi::BufferHandle indices;
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;

    auto operator<=>(const Key&) const = default;
};

struct Kept {
    // Invalid when the device can't make it, such as from a buffer that changes.
    rhi::RayMeshHandle mesh;
    std::uint64_t last_frame = 0;
};

class HardwareRayScene final : public RayScene {
public:
    explicit HardwareRayScene(std::uint64_t triangles_per_frame)
        : m_triangles_per_frame(triangles_per_frame) {}
    HardwareRayScene(const HardwareRayScene&) = delete;
    HardwareRayScene& operator=(const HardwareRayScene&) = delete;

    ~HardwareRayScene() override {
        for (const auto& [key, kept] : m_meshes) {
            if (kept.mesh.is_valid()) {
                m_device->destroy_ray_mesh(kept.mesh);
            }
        }
    }

    core::Result<void> start(rhi::Device& device) override {
        if (!device.supports_ray_scenes()) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                device.features().ray_tracing
                    ? "the graphics card can trace rays, but this needs the 'vulkan' or "
                      "'directx12' graphics module and 'ray_tracing = true' under [rhi]"
                    : "this graphics card can't trace rays"};
        }
        m_device = &device;
        return {};
    }

    bool build(rhi::CommandList& commands, std::span<const Solid> solids,
               std::span<std::uint8_t> included) override {
        std::ranges::fill(included, std::uint8_t{0});
        if (m_device == nullptr) {
            return false;
        }
        ++m_frame;
        m_instances.clear();
        std::uint64_t left = m_triangles_per_frame;
        for (std::size_t index = 0; index < solids.size(); ++index) {
            const Solid& solid = solids[index];
            if (m_instances.size() == k_most_solids) {
                break;
            }
            const Key key{.vertices = solid.vertices,
                          .indices = solid.indices,
                          .first_index = solid.first_index,
                          .index_count = solid.index_count};
            auto found = m_meshes.find(key);
            if (found == m_meshes.end()) {
                // One at least, however large it is.
                const std::uint64_t triangles = solid.index_count / 3;
                if (triangles > left && left < m_triangles_per_frame) {
                    continue;
                }
                left -= std::min(left, triangles);
                const core::Result<rhi::RayMeshHandle> made =
                    m_device->create_ray_mesh({.vertices = solid.vertices,
                                               .vertex_stride = solid.vertex_stride,
                                               .indices = solid.indices,
                                               .first_index = solid.first_index,
                                               .index_count = solid.index_count,
                                               .changes = solid.changes});
                found = m_meshes
                            .emplace(key, Kept{.mesh = made.has_value() ? made.value()
                                                                        : rhi::RayMeshHandle{}})
                            .first;
            }
            found->second.last_frame = m_frame;
            if (!found->second.mesh.is_valid()) {
                continue;
            }
            const std::array<core::Vec4, 4>& columns = solid.to_world.columns;
            m_instances.push_back(
                {.mesh = found->second.mesh,
                 .mask = solid.mask,
                 .has_holes = solid.has_holes,
                 .to_world = {columns[0].x, columns[1].x, columns[2].x, columns[3].x, columns[0].y,
                              columns[1].y, columns[2].y, columns[3].y, columns[0].z, columns[1].z,
                              columns[2].z, columns[3].z},
                 .textures = solid.textures,
                 .values = solid.values});
            included[index] = 1;
        }
        std::erase_if(m_meshes, [&](const auto& entry) {
            if (entry.second.last_frame + k_frames_kept > m_frame) {
                return false;
            }
            if (entry.second.mesh.is_valid()) {
                m_device->destroy_ray_mesh(entry.second.mesh);
            }
            return true;
        });
        if (!commands.build_ray_scene(m_instances)) {
            std::ranges::fill(included, std::uint8_t{0});
            return false;
        }
        return true;
    }

    std::string_view describe() const override {
        return "on the graphics card";
    }

private:
    rhi::Device* m_device = nullptr;
    std::uint64_t m_triangles_per_frame = 0;
    std::uint64_t m_frame = 0;
    std::map<Key, Kept> m_meshes;
    std::vector<rhi::RayInstance> m_instances;
};

core::Result<std::unique_ptr<RayScene>> create(const core::Config& config) {
    // How many triangles are made ready for rays in one frame, so that a room that comes in doesn't
    // hold it up.
    const std::int64_t triangles =
        config.get_int("ray_scene.triangles_per_frame").value_or(1'000'000);
    if (triangles < 1 || triangles > 1'000'000'000) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'ray_scene.triangles_per_frame' must be from 1 to "
                                       "1000000000, not {}",
                                       triangles)};
    }
    return std::unique_ptr<RayScene>{
        std::make_unique<HardwareRayScene>(static_cast<std::uint64_t>(triangles))};
}

} // namespace

[[nodiscard]] core::Result<void> register_ray_scene_hardware(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<RayScene>{.name = "hardware", .create = &create});
}

} // namespace dream::modules
