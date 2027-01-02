#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/frame_generation/frame_generation.h"
#include "dream/ray_scene/ray_scene.h"
#include "dream/renderer/baked_light.h"
#include "dream/renderer/crowd.h"
#include "dream/renderer/material_shader.h"
#include "dream/renderer/water_surface.h"
#include "dream/rhi/rhi.h"
#include "dream/ui/draw_list.h"
#include "dream/upscaler/upscaler.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::renderer {

// Draws a game's 3D scene, its debug lines and its interface layers, from plain data the runtime
// gathers from the world each frame (ADR 0030). The runtime keeps everything about the world:
// entities, components, scene files and loading models. A renderer only draws, so a project can
// swap how it draws, and with what, by editing its module list.

// The vertices of every model, as runtime models are built.
struct MeshVertex {
    core::Vec3 position;
    core::Vec3 normal;
    core::Vec2 uv;
    // The direction in which `uv.x` grows along the surface, for normal maps, with w = 1 or -1
    // saying which way the bitangent, cross(normal, tangent) * w, points. All zero when unknown,
    // and then normal maps are ignored there (ADR 0033).
    core::Vec4 tangent{};
    // For skinned parts (ADR 0036): up to four joints, as indices into the part's joint matrices,
    // and how much each moves the vertex, out of 255, adding up to 255. For other parts, `joints`
    // is the vertex's color, red, green, blue and alpha out of 255, which only a game's material
    // shaders read (ADR 0143), and `weights` is unused.
    std::array<std::uint8_t, 4> joints{};
    std::array<std::uint8_t, 4> weights{};
};

// How a surface's alpha is used, as glTF's alphaMode (ADR 0034).
enum class AlphaMode : std::uint8_t {
    // Alpha is ignored, and the surface hides what is behind it.
    Opaque,
    // Pixels whose alpha is below the cutoff aren't drawn, and the rest are opaque: leaves, fences,
    // cut-out decals. They cast cut-out shadows.
    Mask,
    // Blended over what is behind it by its alpha: glass, water, smoke. Drawn after everything
    // opaque, farthest first, and casting no shadow.
    Blend,
};

// How a surface looks, in glTF's metallic-roughness model (ADR 0033). Factors multiply their
// textures, and a missing texture reads as white, so the factors alone apply.
struct MeshMaterial {
    // Linear. Its alpha is the surface's opacity for the Mask and Blend alpha modes.
    core::Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
    // 0 for dielectrics such as wood, stone and plastic; 1 for bare metal. The texture's blue
    // channel.
    float metallic = 0.0f;
    // 0 mirror-smooth, 1 fully matte. The texture's green channel.
    float roughness = 0.5f;
    // How strongly the normal map tilts the surface.
    float normal_scale = 1.0f;
    // How much of the occlusion texture's red channel darkens ambient light.
    float occlusion_strength = 1.0f;
    // Light the surface gives off, linear and in the same units as the sun's intensity.
    core::Vec3 emissive{0.0f, 0.0f, 0.0f};
    // How the base color's alpha, its factor times its texture's, is used.
    AlphaMode alpha_mode = AlphaMode::Opaque;
    // The alpha below which a Mask surface isn't drawn.
    float alpha_cutoff = 0.5f;
    // Both faces are drawn, and lit from the side seen, as for leaves and thin glass. Otherwise
    // only the front faces, counter-clockwise ones, are drawn.
    bool double_sided = false;

    // sRGB colors.
    rhi::TextureHandle base_color_texture{};
    // Tangent-space normals, linear: red +X along the tangent, green +Y along the bitangent.
    rhi::TextureHandle normal_texture{};
    // Linear: roughness in green, metallic in blue. The same texture can also be the occlusion.
    rhi::TextureHandle metallic_roughness_texture{};
    // Linear: ambient occlusion in red.
    rhi::TextureHandle occlusion_texture{};
    // sRGB colors.
    rhi::TextureHandle emissive_texture{};
};

// The vertices of debug lines, two per line.
struct LineVertex {
    core::Vec3 position;
    core::Vec4 color;
};

// A simpler version of a part, in the same buffers: another range of indices over its vertices.
struct MeshLod {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    // How far, at most, it strays from the full part, in model space.
    float error = 0.0f;
};

// A part of a model in clusters, of at most 64 vertices and 124 triangles each, so that a graphics
// card with mesh shaders leaves out those that aren't seen (ADR 0194). The buffer is a storage
// buffer that a model's parts share, of elements of four 32-bit numbers:
//
// - Three for each cluster: the middle of a ball around it and its radius; which way its triangles
//   face, and the cutoff that says from where they all face away, as mesh_clusterer::Cluster has
//   them; and its first vertex, its first triangle, and how many it has of each.
// - From `vertices_at`, the clusters' vertices, as indices of the model's, four to an element.
// - From `triangles_at`, their triangles, four to an element: each three indices of the cluster's
//   vertices, in a number's lowest three bytes.
struct MeshClusters {
    rhi::BufferHandle buffer;
    // The part's own.
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    std::uint32_t vertices_at = 0;
    std::uint32_t triangles_at = 0;
};

// One part of one model: a range of its 32-bit indices, drawn with one material.
struct MeshDraw {
    rhi::BufferHandle vertices;
    rhi::BufferHandle indices;
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    // Model space to world space.
    core::Mat4 model;
    // The material, with its base color already multiplied by the instance's tint.
    MeshMaterial material;
    bool casts_shadows = true;
    // Around the part, in model space, for skipping parts out of view. Empty when unknown, and then
    // the part is always drawn.
    core::Aabb bounds;
    // Simpler versions, each simpler than the last, for when the part is small on screen. The
    // renderer may draw one in place of the full range (ADR 0032).
    std::span<const MeshLod> lods;
    // For a skinned part (ADR 0036), each joint's skinning matrix, from the part's vertices to the
    // model's space as the skeleton is posed this frame, which the vertices' joints index. At most
    // k_max_joints. Empty for a part that isn't skinned. `bounds` then holds the posed part.
    // Parts of one skin share one span, which the renderer sends once a frame (ADR 0071).
    std::span<const core::Mat4> joint_matrices;
    // The game's shader for the part's material (ADR 0143), from load_material_shader, or 0 for the
    // standard surface, which it also gets when the shader can't be drawn.
    MaterialShaderId shader = 0;
    // The shader's parameters, MaterialShaderInfo::size bytes. Parts that share one span, and all
    // else, can be drawn together.
    std::span<const std::byte> shader_parameters{};
    // Whether the shader moves the part's vertices, or cuts holes that change with time, so that
    // its shadow is drawn with the shader too, every frame. `bounds` then has room for the moves.
    bool shader_moves = false;
    // Two numbers for the shader to read that may differ between parts drawn together, and two
    // more.
    core::Vec2 entity_values{};
    core::Vec2 more_entity_values{};
    // The same in every frame for the same part of the same entity, and no other's in one frame, so
    // that a renderer can tell how the part moved since the last frame (ADR 0163). 0 when unknown:
    // the part is then taken to stand still.
    std::uint64_t id = 0;
    // Whether decals show on it (ADR 0165). Skinned parts never have them.
    bool takes_decals = true;
    // The part in clusters, for a renderer whose use_clusters returned true, or none.
    MeshClusters clusters{};
    // False for a part known to be out of the camera's sight, such as behind a wall (ADR 0172). It
    // still casts its shadow.
    bool in_sight = true;
    // Whether its vertices differ from the last frame's in the same buffer, such as a face's (ADR
    // 0198), so that a shadow kept from then doesn't fit.
    bool reshaped = false;
    // How many vertices `vertices` holds, for a renderer that moves a skinned or reshaped part's
    // itself so that rays hit them (ADR 0202). 0 when unknown, and rays then miss such a part.
    std::uint32_t vertex_count = 0;
};

// One part drawn in thousands of places, such as grass, for which the graphics card itself works
// out which are in view and how simple each may be (ADR 0191).
struct Crowd {
    // What is drawn. Its `model`, `joint_matrices`, `id` and `in_sight` aren't used, and it can't
    // be blended.
    MeshDraw mesh;
    // A storage buffer of CrowdCopy, and the cells that share them out.
    rhi::BufferHandle copies;
    std::span<const CrowdCell> cells;
    // How far from the camera copies are drawn, in meters, and how much of that, at its end, they
    // shrink away over.
    float reach = 80.0f;
    float fade = 0.2f;
    // How far from the camera they cast shadows.
    float shadow_reach = 30.0f;
};

// How a material that uses one of the game's shaders is drawn, for prepare_material_shader.
struct MaterialShaderUse {
    AlphaMode alpha_mode = AlphaMode::Opaque;
    bool double_sided = false;
    bool skinned = false;
    bool moves = false;
};

// The most joints one skinned part can use: a vertex names its joints as bytes (ADR 0036).
inline constexpr std::size_t k_max_joints = 256;

// The camera, as runtime::camera_view gives it.
struct View {
    core::Mat4 view_projection;
    core::Vec3 eye;
    float z_near = 0.1f;
    float z_far = 100.0f;
};

// The scene's one directional light.
struct Sunlight {
    // The way the light travels.
    core::Vec3 direction{-0.4f, -1.0f, -0.5f};
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.3f;
    float ambient = 0.3f;
    bool casts_shadows = true;
};

// The scene's surroundings (ADR 0040): an HDR image all around it, whose light every surface
// receives from each side and shiny ones reflect, in place of the sun's flat ambient light.
struct Environment {
    // An equirectangular image, longitude across and latitude down with +Y up, in Rgba16Float, with
    // `levels` mip levels: level 0 sharp, each next one as a rougher surface reflects it, fully
    // rough at levels - 2, and at the last level what a matte surface receives from each side,
    // cosine-weighted and divided by pi. runtime::EnvironmentAsset makes it.
    rhi::TextureHandle radiance;
    std::uint32_t levels = 1;
    // Multiplies its light, in the sun's units: 1 keeps the image's values.
    float intensity = 1.0f;
    // How far it is turned around +Y, in radians.
    float rotation = 0.0f;
    // Whether it is drawn behind the scene, where nothing else is, in place of the clear color.
    bool background = true;
    // The sun's disc over it (ADR 0185): the way to it, with length 1, how bright it is, in the
    // sun's units, and half its width in radians, 0 for none.
    core::Vec3 to_sun{0.0f, 1.0f, 0.0f};
    core::Vec3 sun_light{0.0f, 0.0f, 0.0f};
    float sun_radius = 0.0f;
};

// Fog over the 3D scene (ADR 0146): it hides what is far, and with a falloff lies low, as mist in a
// valley. Interface layers, sprites and debug lines have none.
struct Fog {
    // Linear, in the sun's units, as it looks where it hides everything.
    core::Vec3 color{0.75f, 0.82f, 0.9f};
    // How much it thickens with each meter, at `height`: 1 / density meters hide 63%.
    float density = 0.03f;
    // How far from the camera it starts, in meters.
    float start = 0.0f;
    // How fast it thins going up, and thickens going down: by 1 / falloff meters above `height`, it
    // is 37% as dense. 0 makes it the same at every height.
    float height = 0.0f;
    float falloff = 0.0f;
    // The most it hides, from 0 to 1.
    float most = 1.0f;
    // How much of that covers the environment drawn behind the scene, straight up. At the horizon
    // it covers as much as it does what is furthest away.
    float sky = 0.5f;
    // Added to its color toward the sun.
    core::Vec3 sun_color{0.0f, 0.0f, 0.0f};
    // How much of the light of the sun and of point and spot lights it catches, so that beams and
    // glows show in it, broken by their shadows (ADR 0164): 0 for none, and 1 for all that thick
    // fog would. Only some renderers draw it, such as 'forward_hd'.
    float scattering = 0.0f;
    // How much of that light goes on toward where it was going: from 0, every way alike, to near 1,
    // which makes lights glow when looked at and hardly show from the side. Below 0 it goes back.
    float forwardness = 0.4f;
    // How far from the camera light shows in it, in meters. Nearer is finer.
    float reach = 64.0f;
    // How much it gathers in patches, with thinner air between them (ADR 0186): 0 is even, and at 1
    // some places have none. They are about `patch_size` meters wide, and drift by as many meters
    // each second, by Frame::material_time. Only as far as `reach`, and only some renderers draw
    // it, such as 'forward_hd'.
    float patchiness = 0.0f;
    float patch_size = 6.0f;
    core::Vec3 drift{0.0f, 0.0f, 0.0f};
};

// Fog in one place, such as mist in a hollow, smoke or a ghost (ADR 0186), over the scene's own. It
// catches the lights as that does, and shows only as far as that one's reach. Only some renderers
// draw it, such as 'forward_hd'.
struct FogPatch {
    // From a cube from -0.5 to 0.5 to the world.
    core::Mat4 box;
    // A ball that fills the box, or the box itself.
    bool round = true;
    // Over the color of the scene's fog, whose light it is in, or of a default Fog without one.
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    // The light it sends out by itself.
    core::Vec3 glow{0.0f, 0.0f, 0.0f};
    // How much it thickens with each meter, inside.
    float density = 0.3f;
    // How much of the way to its middle it thins out toward its edge, from 0 to 1.
    float edge = 0.6f;
    // As Fog's.
    float patchiness = 0.0f;
    float patch_size = 2.0f;
    core::Vec3 drift{0.0f, 0.0f, 0.0f};
};

// The scene's wind, which the game's material shaders read (ADR 0147). It moves nothing by itself.
struct Wind {
    // Where it blows, in the world. Only its direction along the ground counts.
    core::Vec3 direction{1.0f, 0.0f, 0.0f};
    // 1 is the wind that shaders are made for, 0 is none.
    float strength = 1.0f;
    // How much gusts add and take away, from 0 to 1, as a share of the strength.
    float gusts = 0.5f;
};

// A light other than the sun (ADR 0037): a point that shines every way, or a spot that shines in a
// cone. Neither casts shadows.
enum class LightType : std::uint8_t { Point, Spot };

struct Light {
    LightType type = LightType::Point;
    core::Vec3 position;
    // Where a spot points. Unit length.
    core::Vec3 direction{0.0f, 0.0f, -1.0f};
    // Linear. With `intensity`, what a white matte surface facing it 1 m away reflects, in the
    // sun's units, falling off with the square of the distance.
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
    // How far it reaches, in meters: its light fades smoothly to nothing there.
    float range = 10.0f;
    // A spot's cone, as angles from its direction, in radians: full inside the inner one, fading
    // to nothing at the outer one.
    float inner_angle = 0.35f;
    float outer_angle = 0.6f;
    // Whether it casts shadows, where the renderer draws them (ADR 0059, 0060).
    bool casts_shadows = false;
    // A picture that a spot shines through, as a slide in a projector (ADR 0165): sRGB colors,
    // white where all its light passes, over the square around its outer cone. Invalid for none,
    // and only some renderers have them, such as 'forward_hd'.
    rhi::TextureHandle pattern{};
    // The way to the picture's right, in the world.
    core::Vec3 right{1.0f, 0.0f, 0.0f};
};

// A picture laid over the scene's surfaces (ADR 0165), such as a stain, a crack or a poster, and
// lit as part of them. Only some renderers draw it, such as 'forward_hd'.
struct Decal {
    // From its box to the world: a cube 1 across around the origin, with the picture's right along
    // +X and its top along +Y. What of the scene is in the box gets the picture, projected along
    // -Z.
    core::Mat4 box;
    // Linear, multiplying the picture, with its opacity in w.
    core::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    // sRGB colors with straight alpha. Invalid for plain white.
    rhi::TextureHandle texture{};
    // Tangent-space normals, linear, as a material's, which tilt the surface's own. Invalid for
    // none.
    rhi::TextureHandle normal_texture{};
    float normal_scale = 1.0f;
    // The surface's, where the decal covers it.
    float roughness = 0.8f;
    // How far from facing the picture a surface may be turned before it no longer shows, in
    // radians.
    float fade_angle = 1.3f;
};

// How the scene's colors are finished, as a film's are (ADR 0166). The interface, sprites and debug
// lines keep theirs. Only some renderers do it, such as 'forward_hd'.
struct ColorGrading {
    // In stops: each 1 doubles the light, and each -1 halves it.
    float exposure = 0.0f;
    // From -1, cold and blue, to 1, warm and orange.
    float temperature = 0.0f;
    // From -1, green, to 1, magenta.
    float tint = 0.0f;
    // 1 leaves them as they are. No contrast is gray, and no saturation black and white.
    float contrast = 1.0f;
    float saturation = 1.0f;
    // The dark, the middle and the bright parts' color: added, as a power, and as a factor.
    core::Vec3 lift{0.0f, 0.0f, 0.0f};
    core::Vec3 gamma{1.0f, 1.0f, 1.0f};
    core::Vec3 gain{1.0f, 1.0f, 1.0f};
    // The colors to show in place of others, as made in an image editor from a table that changes
    // none: N squares of N by N texels side by side, red across and green down each, and one square
    // for each step of blue. The colors as the window shows them, read as they are, in Rgba8Unorm.
    // Invalid for none.
    rhi::TextureHandle table{};
    // N.
    std::uint32_t table_size = 32;
    // How much of the table to use, from 0 to 1.
    float table_strength = 1.0f;
};

// How a batch of particles combines with what is behind it (ADR 0038).
enum class ParticleBlend : std::uint8_t {
    // Over what is behind them by their opacity: smoke, dust, leaves. Drawn farthest first.
    Alpha,
    // Adding their light to what is behind them: fire, sparks, magic. They never darken, and their
    // order doesn't matter.
    Additive,
};

// One particle, drawn as a square facing the camera.
struct ParticleQuad {
    // Its middle, in world space.
    core::Vec3 position;
    // Across, in meters.
    float size = 0.0f;
    // Linear, multiplying the texture, with its opacity in w. Not premultiplied.
    core::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    // In radians, turning it around the view direction.
    float rotation = 0.0f;
    // The part of the texture it shows, as texture coordinates from the top left: left, top, right,
    // bottom, such as one frame of a flipbook (ADR 0055). Unused without a texture.
    core::Vec4 uv{0.0f, 0.0f, 1.0f, 1.0f};
};

// Particles drawn with one texture and one way of blending, such as one emitter's.
struct ParticleBatch {
    std::span<const ParticleQuad> particles;
    // sRGB colors with straight alpha. Invalid draws each particle as a soft round dot.
    rhi::TextureHandle texture;
    ParticleBlend blend = ParticleBlend::Alpha;
    // Particles a module moves on the GPU (ADR 0066), in place of `particles`: a storage buffer of
    // `gpu_count` instances, four 16-byte elements each, the middle and size across, the linear
    // color with opacity, the rotation's cosine and sine, and the part of the texture shown, left,
    // top, right and bottom. Those of size 0 aren't drawn. They are drawn in the buffer's order,
    // not sorted. Only `gpu_count` are drawn, from `gpu_first`, wrapping after the last of the
    // buffer's `gpu_slots` (ADR 0079); 0 slots means `gpu_count`. The renderer reads them as its
    // draws' instances (ADR 0080).
    rhi::BufferHandle gpu_instances;
    std::uint32_t gpu_count = 0;
    std::uint32_t gpu_first = 0;
    std::uint32_t gpu_slots = 0;
    // Where they are, in world space, for ordering this batch among the frame's blended ones.
    core::Vec3 gpu_origin;
};

// One point of a trail (ADR 0057): a ribbon facing the camera that passes through its points in
// order, as wide and colored as each point says, changing evenly in between.
struct TrailPoint {
    // In world space.
    core::Vec3 position;
    // Across, in meters.
    float width = 0.1f;
    // Linear, with its opacity in w. Not premultiplied.
    core::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

// Trails drawn with one texture and one way of blending, such as one emitter's.
struct TrailBatch {
    // Every trail's points, one trail after another, each from its tail to its head.
    std::span<const TrailPoint> points;
    // How many points each trail has, in order: the first takes points[0, lengths[0]), and so on.
    // A trail of fewer than two points draws nothing.
    std::span<const std::uint32_t> lengths;
    // sRGB colors with straight alpha, along the trail from its tail (u = 0) to its head (u = 1)
    // and across it. Invalid draws each trail brightest along its middle, fading to its edges.
    rhi::TextureHandle texture;
    ParticleBlend blend = ParticleBlend::Additive;
    // Or, for particles moved on the GPU (ADR 0066), with no points: a storage buffer of
    // `gpu_count` trails, each keeping up to `gpu_points` points, as particles::GpuParticles gives
    // them. Each is built into a ribbon on the GPU, narrowing and fading from its particle to
    // where it was oldest, as Particles makes the CPU's. Only `gpu_count` are drawn, from
    // `gpu_first`, wrapping after the last of the buffer's `gpu_slots` (ADR 0079); 0 slots means
    // `gpu_count`.
    rhi::BufferHandle gpu_trails;
    std::uint32_t gpu_count = 0;
    std::uint32_t gpu_points = 0;
    std::uint32_t gpu_first = 0;
    std::uint32_t gpu_slots = 0;
};

// How a sprite's texture is read (ADR 0039).
enum class SpriteFilter : std::uint8_t {
    // Each screen pixel takes the nearest texel, so pixel art stays crisp at any size.
    Pixel,
    // Blended between texels, with mipmaps, for painted or high-resolution art.
    Smooth,
};

// One sprite: a rectangle of a texture, placed in the 2D world's XY plane, +Y up.
struct SpriteQuad {
    // Where its pivot is, in world units.
    core::Vec2 position;
    // Across and up, in world units.
    core::Vec2 size{1.0f, 1.0f};
    // The point it is placed and turned by, from {0, 0} at its bottom left to {1, 1} at its top
    // right.
    core::Vec2 pivot{0.5f, 0.5f};
    // In radians, counter-clockwise.
    float rotation = 0.0f;
    // The part of the texture it shows, as texture coordinates from the top left: left, top,
    // right, bottom. A rectangle given right to left, or bottom to top, flips the sprite.
    core::Vec4 uv{0.0f, 0.0f, 1.0f, 1.0f};
    // Linear, multiplying the texture, with its opacity in w.
    core::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

// Sprites drawn with one texture, in the order given.
struct SpriteBatch {
    std::span<const SpriteQuad> sprites;
    // sRGB colors with straight alpha. Invalid draws white rectangles.
    rhi::TextureHandle texture;
    // In pixels, for the Pixel filter.
    std::uint32_t texture_width = 1;
    std::uint32_t texture_height = 1;
    SpriteFilter filter = SpriteFilter::Pixel;
};

// A layer of the game's interface, drawn over the scene in the order given, moved by `offset`
// pixels.
struct UiLayer {
    const ui::DrawList* list = nullptr;
    core::Vec2 offset;
};

// Everything one frame draws. The spans only need to live during render.
struct Frame {
    platform::SurfaceSize size;
    rhi::ClearColor clear_color{0.45f, 0.60f, 0.80f, 1.0f};
    // Without a view, only the interface layers are drawn, over the clear color.
    std::optional<View> view;
    std::optional<Sunlight> sun;
    // Without one, the sun's ambient light lights the scene evenly from every side.
    std::optional<Environment> environment;
    // Point and spot lights. A renderer may draw only some, such as the nearest, when there are
    // more than it takes.
    std::span<const Light> lights;
    std::span<const MeshDraw> meshes;
    // Drawn over the scene's surfaces, blended ones included, and hidden behind opaque ones.
    std::span<const ParticleBatch> particles;
    // Drawn with the particles, the same way (ADR 0057).
    std::span<const TrailBatch> trails;
    // The 2D camera, from the 2D world's XY plane to clip space (ADR 0039). Without one, no sprites
    // are drawn.
    std::optional<core::Mat4> sprite_view;
    // Drawn over the 3D scene, if there is one, batch after batch and each in its order, without
    // depth: later ones cover earlier ones. Debug lines use the 2D camera when there is no 3D one.
    std::span<const SpriteBatch> sprites;
    std::span<const LineVertex> lines;
    std::span<const UiLayer> ui_layers;
    // The texture an interface draw command names, by its id. Invalid draws as white.
    std::function<rhi::TextureHandle(ui::TextureId)> ui_texture;
    // Applied last, to the scene and the interface together: a matrix over the linear colors shown,
    // of which the upper left 3x3 is used, such as a filter for color-blind players (ADR 0103).
    // Without one, the frame costs nothing more.
    std::optional<core::Mat4> color_filter;
    // The time that the game's material shaders read, in seconds (ADR 0143).
    float material_time = 0.0f;
    // Without one, the scene has no fog. A renderer may draw none (ADR 0146).
    std::optional<Fog> fog;
    // Without one, material shaders read a wind of 0 (ADR 0147).
    std::optional<Wind> wind;
    // Each over those before it.
    std::span<const Decal> decals{};
    // Without one, the scene's colors are shown as they are.
    std::optional<ColorGrading> grading{};
    // The nearest are drawn when there are more than a renderer takes. They need no `fog`.
    std::span<const FogPatch> fog_patches{};
    // The nearest are drawn when there are more than a renderer takes (ADR 0187).
    std::span<const BakedLight> baked_light{};
    // Only for a renderer whose draws_crowds is true (ADR 0191).
    std::span<const Crowd> crowds{};
    // Only for a renderer whose draws_water is true (ADR 0193).
    std::span<const WaterSurface> water{};
};

// What one frame drew, for profiling and tests.
struct FrameStats {
    std::uint32_t draws = 0;
    std::uint32_t shadow_casters = 0;
    std::uint32_t lines = 0;
    std::uint32_t ui_commands = 0;
    // Parts skipped because they were out of the camera's view.
    std::uint32_t culled = 0;
    // Parts skipped in shadow cascades and spot lights' shadows they were outside of, once for
    // each.
    std::uint32_t shadow_culled = 0;
    // Draw commands recorded for the scene and its shadows, each drawing one or more parts.
    std::uint32_t draw_calls = 0;
    // Parts drawn with one of their simpler versions.
    std::uint32_t simplified = 0;
    // The clusters of parts drawn in clusters, before the graphics card left any out (ADR 0194).
    std::uint32_t clusters = 0;
    // Parts blended over the scene, which `draws` also counts.
    std::uint32_t blended = 0;
    // Parts skinned by their joints, which `draws` also counts.
    std::uint32_t skinned = 0;
    // Point and spot lights in view that the frame was lit with, and those left out for being
    // more than the renderer takes.
    std::uint32_t lights = 0;
    std::uint32_t lights_dropped = 0;
    // Spot lights whose shadows were drawn, and those that cast shadows but were left out for
    // being more than the renderer draws.
    std::uint32_t spot_shadows = 0;
    std::uint32_t spot_shadows_dropped = 0;
    // The same for point lights.
    std::uint32_t point_shadows = 0;
    std::uint32_t point_shadows_dropped = 0;
    // Views of spot and point lights' shadows kept from an earlier frame, not drawn again, as
    // nothing they see changed (ADR 0061).
    std::uint32_t shadow_views_kept = 0;
    // Particles drawn, and those left out for being more than the renderer takes in a frame.
    std::uint32_t particles = 0;
    std::uint32_t particles_dropped = 0;
    // Sprites drawn, tiles of tile maps included.
    std::uint32_t sprites = 0;
    // Trails drawn, and their segments: the ribbon between two points.
    std::uint32_t trails = 0;
    std::uint32_t trail_segments = 0;
    // Decals in view, drawn over the scene's surfaces.
    std::uint32_t decals = 0;
    // Rooms in view whose light was worked out beforehand.
    std::uint32_t baked_rooms = 0;
    // Copies of crowds given to the graphics card to choose from, for the camera and for shadows,
    // and those left out for being more than the renderer takes.
    std::uint32_t crowd_copies = 0;
    std::uint32_t crowd_shadows = 0;
    std::uint32_t crowd_dropped = 0;
    // Stretches of water drawn.
    std::uint32_t water = 0;
    // Whether an upscaler made the scene's picture as large as the window.
    bool upscaled = false;
    // Parts that rays could hit, and the lights, the sun among them, whose shadows rays found.
    std::uint32_t ray_solids = 0;
    std::uint32_t ray_lights = 0;
    // Whether rays found what surfaces mirror, and the light between them (ADR 0202).
    bool ray_reflections = false;
    bool ray_light = false;
    // Whether a picture made between the last frame and this one is shown before it (ADR 0204).
    bool generated = false;
};

// What the renderer can do on this device with this project's settings, whatever the quality in use
// turns off: what a settings menu offers, leaving out the rest (ADR 0169).
struct Features {
    bool ambient_occlusion = false;
    bool temporal_anti_aliasing = false;
    bool volumetric_fog = false;
    bool screen_reflections = false;
    // An upscaler, for a render_scale below 1.
    bool upscaling = false;
    // Shadows by rays, where the graphics card traces them (ADR 0201).
    bool ray_traced_shadows = false;
    // Reflections, and light between surfaces, by the same rays (ADR 0202).
    bool ray_traced_reflections = false;
    bool ray_traced_light = false;
    // Pictures made between frames, where the device can show them (ADR 0204).
    bool frame_generation = false;

    friend bool operator==(const Features&, const Features&) = default;
};

// How much of its work a renderer does, below what the project's settings ask for, so a slower GPU
// keeps up (ADR 0105). Each is a ceiling or a reduction: the project's settings with this default
// are drawn in full, and nothing here can add to them.
struct Quality {
    // The 3D scene's size against the window's, across and down, from 0.25 to 1: less is drawn
    // smaller and stretched to fit, or made larger by an upscaler where there is one (ADR 0167).
    // The interface, sprites and debug lines keep the window's size.
    // Only where the scene is drawn in HDR, as it is then drawn apart from the window.
    float render_scale = 1.0f;
    // The sun's shadow map's largest size for each cascade, 0 for no shadows at all. Spot lights'
    // shadows are at most half of it across, and point lights' a quarter.
    std::uint32_t max_shadow_resolution = 8192;
    std::uint32_t max_shadow_cascades = 4;
    // How many filtered samples a pixel takes of a shadow: 1, 4 or 9.
    std::uint32_t max_shadow_samples = 9;
    // At most this many spot lights with shadows, and as many point lights.
    std::uint32_t max_shadowed_lights = 64;
    bool bloom = true;
    bool soft_particles = true;
    // Only a renderer that has them draws these, such as 'forward_hd' (ADR 0163).
    bool ambient_occlusion = true;
    bool temporal_anti_aliasing = true;
    // Light that shows in the fog. Without it, the fog is drawn as other renderers do (ADR 0164).
    bool volumetric_fog = true;
    // Reflections of what is on screen (ADR 0188).
    bool screen_reflections = true;
    // Shadows by rays. Without them, shadows come from shadow maps (ADR 0201).
    bool ray_traced_shadows = true;
    // Reflections by rays. Without them, those of the screen, if it has them; and light between
    // surfaces by rays, without which it comes evenly from all around, or from what was worked out
    // for the room (ADR 0202).
    bool ray_traced_reflections = true;
    bool ray_traced_light = true;
    // Pictures made between frames. Movement looks smoother, and the game answers a little later
    // (ADR 0204).
    bool frame_generation = true;
    // Multiplies how far simpler versions of parts may stray on screen, so they are used nearer.
    float lod_error_scale = 1.0f;
    // Multiplies how far from the camera copies of crowds are drawn, and cast shadows (ADR 0191).
    float crowd_reach_scale = 1.0f;

    friend bool operator==(const Quality&, const Quality&) = default;
};

// Reads one of the game's files, such as "assets:/shaders/forward.vert.spv".
using FileReader = std::function<core::Result<std::vector<std::byte>>(std::string_view path)>;

class SceneRenderer {
public:
    static constexpr std::string_view k_module_interface = "renderer";

    virtual ~SceneRenderer() = default;

    // Called once, before anything else, with the device it draws with for the rest of its life,
    // which outlives it. A renderer reads its settings from the project configuration it was made
    // with.
    [[nodiscard]] virtual core::Result<void> start(rhi::Device& device) = 0;

    // Loads its shaders and what it makes from them, through `read_file`. Called after start,
    // and again whenever those files change, between frames, for hot reloading. A failure keeps
    // what it had before.
    [[nodiscard]] virtual core::Result<void> load_shaders(const FileReader& read_file) = 0;

    // Records the frame into `commands`: it begins and ends its own render passes, ending with
    // one into the window.
    virtual FrameStats render(rhi::CommandList& commands, const Frame& frame) = 0;

    // An optional capability (ADR 0105): draws with this quality from the next frame on. It may
    // make the shadow map and the scene's targets again, waiting for the GPU, so call it between
    // frames and not in every one. Returns whether the renderer has anything to lower, which by
    // default it hasn't.
    virtual bool set_quality(const Quality& quality) {
        (void)quality;
        return false;
    }

    // An optional capability (ADR 0167): has `upscaler` make the scene's picture larger wherever a
    // quality draws it smaller than the window. Called after start and before load_shaders, with
    // one that has started and outlives the renderer, whose shaders its owner loads. Returns
    // whether the renderer uses it, which by default it doesn't.
    virtual bool set_upscaler(upscaler::Upscaler& upscaler) {
        (void)upscaler;
        return false;
    }

    // An optional capability (ADR 0200): keeps what it draws in `scene` too, and traces rays
    // through it for what the project's settings ask, such as shadows. Called after start and
    // before load_shaders, with one that has started and outlives the renderer. Returns whether the
    // renderer uses it, which by default it doesn't.
    virtual bool set_ray_scene(ray_scene::RayScene& scene) {
        (void)scene;
        return false;
    }

    // An optional capability (ADR 0204): has `generator` make a picture between each two frames,
    // and shows it before the second of them, where the device shows two pictures a frame. Called
    // after start and before load_shaders, with one that has started and outlives the renderer,
    // whose shaders its owner loads. Returns whether the renderer uses it, which by default it
    // doesn't.
    virtual bool set_frame_generator(frame_generation::FrameGenerator& generator) {
        (void)generator;
        return false;
    }

    // Valid after start, set_upscaler, set_ray_scene and set_frame_generator. By default, none of
    // them.
    [[nodiscard]] virtual Features features() const {
        return {};
    }

    // An optional capability (ADR 0143): whether it draws games' material shaders, which the two
    // functions below load. By default it doesn't, and draws the standard surface.
    [[nodiscard]] virtual bool draws_material_shaders() const {
        return false;
    }

    // Loads the game's material shader `name`, whose files the build put at material_shader_file.
    // Loading one again, as hot reloading does between frames, keeps its id, and when that fails,
    // what it had before.
    [[nodiscard]] virtual core::Result<MaterialShaderInfo>
    load_material_shader(std::string_view name, const FileReader& read_file) {
        (void)read_file;
        return core::Error{core::ErrorCode::NotFound,
                           "The renderer module draws no material shaders, such as '" +
                               std::string(name) + "'"};
    }

    // Makes what drawing the shader this way needs, as making it in the middle of play could show
    // as a pause. Not required before drawing with it.
    virtual core::Result<void> prepare_material_shader(MaterialShaderId shader,
                                                       const MaterialShaderUse& use) {
        (void)shader;
        (void)use;
        return {};
    }

    // An optional capability (ADR 0187): whether it draws light worked out for rooms beforehand,
    // which the next two functions load. By default it doesn't.
    [[nodiscard]] virtual bool draws_baked_light() const {
        return false;
    }

    // Keeps a room's light for Frame::baked_light to name. It reaches the graphics card over some
    // frames, and is drawn from then on. Fails when it isn't whole, or there is no room left.
    [[nodiscard]] virtual core::Result<BakedRoomId> load_baked_light(BakedRoom room) {
        (void)room;
        return core::Error{core::ErrorCode::NotFound,
                           "The renderer module draws no light worked out beforehand"};
    }

    // Lets go of it, between frames.
    virtual void unload_baked_light(BakedRoomId room) {
        (void)room;
    }

    // An optional capability (ADR 0191): whether it draws Frame::crowds, once load_shaders is done.
    // By default it doesn't, and copies are drawn as meshes of their own.
    [[nodiscard]] virtual bool draws_crowds() const {
        return false;
    }

    // An optional capability (ADR 0193): whether it draws Frame::water, once load_shaders is done.
    // By default it doesn't, and water is drawn as a flat mesh.
    [[nodiscard]] virtual bool draws_water() const {
        return false;
    }

    // An optional capability (ADR 0194). Called once, after start and before load_shaders, by a
    // project that can give models clusters. Returns whether MeshDraw::clusters are drawn on this
    // device: by default they aren't, and models need none.
    virtual bool use_clusters() {
        return false;
    }

    // A line for the log, saying what the renderer chose for this device, such as its HDR format
    // and shadows.
    [[nodiscard]] virtual std::string_view describe() const = 0;
};

} // namespace dream::renderer
