#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/result.h"
#include "dream/rhi/rhi.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace dream::ray_scene {

// Triangles somewhere in the world that light can't go through, as a renderer draws them.
struct Solid {
    // Which rays hit it: those whose mask has a bit in common with this one.
    std::uint8_t mask = 0xFF;
    // Whether a shader decides where it has holes, as of a leaf cut out of its picture.
    bool has_holes = false;
    // Whether its vertices are in a Storage buffer that compute shaders write in every frame, as a
    // character's are (ADR 0202).
    bool changes = false;
    // A Vertex buffer, whose vertices start with their position, a Float3, and are `vertex_stride`
    // bytes apart; and an Index buffer, and which of its 32-bit indices.
    rhi::BufferHandle vertices;
    std::uint32_t vertex_stride = 0;
    rhi::BufferHandle indices;
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    core::Mat4 to_world;
    // What shaders find where a ray hits it, as rhi::RayInstance has them.
    std::array<rhi::TextureHandle, 4> textures{};
    std::array<float, 12> values{};
};

// Keeps the world in the form that a graphics card's ray tracing goes through, so a renderer's
// shaders can ask what is between two places (ADR 0200). The renderer gives it every frame's
// solids, traces the rays itself, and does without them wherever this says no.
//
// Only some renderers use one, such as 'forward_hd'. A project lists it as any other module, and
// runtime::Renderer makes it and gives it to the renderer.
class RayScene {
public:
    static constexpr std::string_view k_module_interface = "ray_scene";

    virtual ~RayScene() = default;

    // Called once, before anything else, with the device that draws, which outlives it. An error
    // where the device can't trace rays.
    [[nodiscard]] virtual core::Result<void> start(rhi::Device& device) = 0;

    // Makes `solids` the scene that the rest of the frame's shaders trace rays through, between two
    // render passes. Writes to `included`, as long as `solids`, 1 for each that is in the scene and
    // 0 for each that isn't, such as one still waiting to be built or in a buffer that changes: the
    // renderer finds another way for those. False when there is no scene this frame, in which case
    // nothing may trace rays.
    virtual bool build(rhi::CommandList& commands, std::span<const Solid> solids,
                       std::span<std::uint8_t> included) = 0;

    // A few words for the log.
    [[nodiscard]] virtual std::string_view describe() const = 0;
};

} // namespace dream::ray_scene
