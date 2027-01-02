// The 'forward' renderer (ADR 0030): one directional light with cascaded shadows (ADR 0029), and
// spot lights' shadows in the same map (ADR 0059), drawn in HDR and tone-mapped with Khronos PBR
// Neutral (ADR 0028), then debug lines and the interface layers over the result. Parts out of the
// camera's view, or out of a shadow cascade or spot light's view, are skipped (ADR 0031). Surfaces
// are lit with glTF's metallic-roughness model and normal maps (ADR 0033). Opaque parts are drawn
// first, then cut-out ones, then blended ones, farthest first (ADR 0034).
// Skinned parts are moved by their joints in the vertex shader, one draw each (ADR 0036).
//
// Point and spot lights (ADR 0037) go to the shaders in a float texture rewritten each frame: the
// lights, then a list of them for each cluster of the view, a box of the screen at a range of
// depths, which every pixel reads only its own of. Built with DREAM_FORWARD_PLUS, this is the
// 'forward_plus' module, which splits the view into 16x9x24 clusters and takes 256 lights; without
// it, 'forward' keeps one cluster of the 16 nearest lights.
//
// Built with DREAM_SPRITES_RENDERER, this is the 'sprites' module, for games without a 3D scene
// (ADR 0053): it draws only the 2D world's sprites, debug lines and the interface, straight into
// the window, and needs only their shaders. It makes no HDR targets, shadow map or lights' texture.
//
// Built with DREAM_FORWARD_HD, this is the 'forward_hd' module, for PCs and consoles (ADR 0163):
// forward_plus's lights, and a pass before the scene's that leaves its depth, its normals and how
// each pixel moved, from which come ambient occlusion and temporal anti-aliasing.

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/math/bounds.h"
#include "dream/core/module_registry.h"
#include "dream/core/process_stats.h"
#include "dream/core/profile.h"
#include "dream/renderer/scene_renderer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using core::Mat4;
using core::Vec3;
using core::Vec4;
using namespace renderer;

// This matches the block of the same name in the module's shaders: forward.slang and shadow.slang
// share it.
struct FrameUniforms {
    Mat4 view_projection;
    Vec4 camera_position;
    Vec4 direction_to_light;
    Vec4 light_color_and_ambient;
    // In the shadow passes, the columns of the view they draw. In the others, the fog (ADR 0146):
    // its color and the most it covers; its density at the camera's height, where it starts and how
    // fast it thins with height; what it adds toward the sun; and how far away the sky counts as
    // and how much of it is covered overhead.
    std::array<Vec4, 4> view_or_fog;
    // The shaders read these as 16 columns, not as an array of matrices, which Adreno drivers
    // misread from uniform blocks. The bytes are the same.
    std::array<Mat4, 4> cascades;
    Vec4 cascade_far;
    Vec4 cascade_normal_offset;
    Vec4 shadow_settings;
    Vec4 camera_forward;
    // The environment: intensity (0 for none), its last level, and its rotation's cosine and sine.
    Vec4 environment;
};

// One instance of a part, as forward.slang reads it per instance: the columns of its model
// matrix and of its normals' matrix, and its material's factors. shadow.slang reads the model
// matrix alone (ADR 0032, ADR 0033).
struct InstanceData {
    std::array<Vec4, 4> model;
    std::array<Vec4, 3> normals;
    Vec4 base_color;
    // Metallic, roughness, normal scale and occlusion strength.
    Vec4 material;
    // Emissive color, and in w which of the material's textures and emission the shader reads,
    // as MaterialFeature bits.
    Vec4 emissive;
};

// What forward.slang reads for a part. Leaving out what a material doesn't have skips texture
// reads, which the ground and plain props would otherwise pay for on every pixel (ADR 0033).
enum MaterialFeature : std::uint32_t {
    k_feature_normal_map = 1,
    k_feature_metallic_roughness_map = 2,
    k_feature_occlusion_map = 4,
    k_feature_emission = 8,
    k_feature_double_sided = 16,
    k_feature_blend = 32,
};

// The passes that draw parts, each with the parts of one alpha mode.
enum class Pass : std::uint8_t {
    Shadow,
    ShadowMasked,
    // forward_hd's first pass over the scene (ADR 0163).
    Prepass,
    PrepassMasked,
    Opaque,
    Masked,
    Blend,
};

bool is_shadow(Pass pass) {
    return pass == Pass::Shadow || pass == Pass::ShadowMasked;
}

bool is_prepass(Pass pass) {
    return pass == Pass::Prepass || pass == Pass::PrepassMasked;
}

// Whether a pass draws a part.
// How far a point is from the nearest of a box: 0 inside.
float distance_to(const core::Aabb& box, Vec3 point) {
    const Vec3 nearest{std::clamp(point.x, box.min.x, box.max.x),
                       std::clamp(point.y, box.min.y, box.max.y),
                       std::clamp(point.z, box.min.z, box.max.z)};
    return core::length(point - nearest);
}

bool in_pass(const MeshDraw& mesh, Pass pass) {
    const AlphaMode mode = mesh.material.alpha_mode;
    switch (pass) {
    case Pass::Shadow:
        return mesh.casts_shadows && mode == AlphaMode::Opaque;
    case Pass::ShadowMasked:
        return mesh.casts_shadows && mode == AlphaMode::Mask;
    case Pass::Prepass:
    case Pass::Opaque:
        return mode == AlphaMode::Opaque;
    case Pass::PrepassMasked:
    case Pass::Masked:
        return mode == AlphaMode::Mask;
    case Pass::Blend:
        return mode == AlphaMode::Blend;
    }
    return false;
}

float material_features(const MeshMaterial& material) {
    std::uint32_t features = 0;
    if (material.normal_texture.is_valid() && material.normal_scale != 0.0f) {
        features |= k_feature_normal_map;
    }
    if (material.metallic_roughness_texture.is_valid()) {
        features |= k_feature_metallic_roughness_map;
    }
    if (material.occlusion_texture.is_valid() && material.occlusion_strength != 0.0f) {
        features |= k_feature_occlusion_map;
    }
    if (material.emissive.x > 0.0f || material.emissive.y > 0.0f || material.emissive.z > 0.0f) {
        features |= k_feature_emission;
    }
    if (material.double_sided) {
        features |= k_feature_double_sided;
    }
    if (material.alpha_mode == AlphaMode::Blend) {
        features |= k_feature_blend;
    }
    return static_cast<float>(features);
}

// Where forward.slang reads a material's textures, besides the base color at slot 0.
constexpr std::uint32_t k_normal_slot = 3;
constexpr std::uint32_t k_metallic_roughness_slot = 4;
constexpr std::uint32_t k_occlusion_slot = 5;
constexpr std::uint32_t k_emissive_slot = 6;
static_assert(k_emissive_slot < rhi::k_texture_slots);

struct ToneMapConstants {
    Vec4 settings;
    Vec4 bloom_texel;
};

// forward_hd's, with the scene's color grading (ADR 0166), as tonemap.slang has it with DREAM_HD.
struct GradingConstants {
    ToneMapConstants tone_map;
    Vec4 balance;
    Vec4 lift_contrast;
    Vec4 gamma_saturation;
    Vec4 gain_table;
};
static_assert(sizeof(GradingConstants) <= rhi::k_max_push_constant_size);

// The factors that show light of one color as white, from -1 to 1 for each (ADR 0166): blue taken
// for red or the other way, and green for both. White keeps its brightness.
[[maybe_unused]] Vec3 white_balance(float temperature, float tint) {
    const Vec3 balance{std::exp2(0.5f * temperature + 0.15f * tint), std::exp2(-0.3f * tint),
                       std::exp2(-0.5f * temperature + 0.15f * tint)};
    return balance * (1.0f / (0.2126f * balance.x + 0.7152f * balance.y + 0.0722f * balance.z));
}

[[maybe_unused]] GradingConstants grading_constants(const ToneMapConstants& tone_map,
                                                    const std::optional<ColorGrading>& wanted) {
    GradingConstants constants{.tone_map = tone_map};
    if (!wanted.has_value()) {
        return constants;
    }
    const ColorGrading& grading = *wanted;
    const Vec3 balance =
        white_balance(grading.temperature, grading.tint) * std::exp2(grading.exposure);
    const auto power = [](float gamma) { return 1.0f / std::max(gamma, 0.01f); };
    constants.balance = Vec4{balance.x, balance.y, balance.z, 1.0f};
    constants.lift_contrast =
        Vec4{grading.lift.x, grading.lift.y, grading.lift.z, std::max(grading.contrast, 0.0f)};
    constants.gamma_saturation = Vec4{power(grading.gamma.x), power(grading.gamma.y),
                                      power(grading.gamma.z), std::max(grading.saturation, 0.0f)};
    constants.gain_table = Vec4{grading.gain.x, grading.gain.y, grading.gain.z,
                                grading.table.is_valid() && grading.table_size > 1
                                    ? std::clamp(grading.table_strength, 0.0f, 1.0f)
                                    : 0.0f};
    constants.tone_map.bloom_texel.z = static_cast<float>(grading.table_size);
    return constants;
}

// The rows of color_filter.slang's matrix (ADR 0103).
struct ColorFilterConstants {
    Vec4 red;
    Vec4 green;
    Vec4 blue;
};

struct UiConstants {
    core::Vec2 scale;
    core::Vec2 offset;
    float premultiplied = 0.0f;
};

// One particle, as particles.slang reads it per instance (ADR 0038): its middle and size, its color,
// the cosine and sine of its rotation, and the part of the texture it shows, such as a flipbook's
// frame (ADR 0055). Particles moved on the GPU are drawn from the same, as their compute shader
// writes it (ADR 0066, 0080).
struct ParticleInstance {
    Vec4 position_size;
    Vec4 color;
    Vec4 turn;
    Vec4 uv_rect;
};

struct ParticleConstants {
    Vec4 right;
    Vec4 up;
    Vec4 settings;
    // x: 1 if additive. y, z and w: unused.
    Vec4 batch;
};

// The most particles one frame draws: 1.5 MB of the frame's 4 MB of per-frame memory.
constexpr std::size_t k_max_particles_per_frame = 32768;
// How many particles one draw takes at most.
constexpr std::size_t k_max_particles_per_draw = 8192;

// The corners of a particle's square, and its two triangles, counter-clockwise from the camera.
constexpr std::array<core::Vec2, 4> k_quad_corners{
    core::Vec2{-0.5f, -0.5f}, core::Vec2{0.5f, -0.5f}, core::Vec2{0.5f, 0.5f},
    core::Vec2{-0.5f, 0.5f}};
constexpr std::array<std::uint32_t, 6> k_particle_indices{0, 1, 2, 0, 2, 3};

// One sprite, as sprites.slang reads it per instance (ADR 0039): position and size, texture
// rectangle, color, and pivot with the rotation's cosine and sine.
struct SpriteInstance {
    Vec4 position_size;
    Vec4 uv_rect;
    Vec4 color;
    Vec4 pivot_turn;
};

struct SpriteConstants {
    Vec4 settings;
};

// How many sprites one draw takes at most.
constexpr std::size_t k_max_sprites_per_draw = 8192;

static_assert(sizeof(ParticleInstance) == 64);

// One corner of a trail's ribbon, as trails.slang reads it (ADR 0057): where it is, along and
// across the trail, and its color.
struct TrailVertex {
    Vec3 position;
    core::Vec2 uv;
    Vec4 color;
};

struct TrailConstants {
    Vec4 settings;
};

// For trails of particles moved on the GPU (ADR 0066), as trails_gpu.slang reads them: the same
// settings, then the camera's place, and in w, how many points each trail keeps.
struct GpuTrailConstants {
    Vec4 settings;
    Vec4 eye_points;
};

// The most points a particle's trail keeps, as both particle modules allow.
constexpr std::uint32_t k_max_trail_points = 32;
// Every segment a trail of the most points can have, of the head and the points it keeps: two
// triangles each, as trails_gpu.slang reads them, its point along the trail and its edge, 0 or 1.
// A trail with fewer draws the rest with no length.
constexpr std::array<core::Vec2, 6 * k_max_trail_points> k_trail_ribbon = [] {
    std::array<core::Vec2, 6 * k_max_trail_points> corners{};
    for (std::uint32_t segment = 0; segment < k_max_trail_points; ++segment) {
        const auto tail = static_cast<float>(segment);
        const float head = tail + 1.0f;
        const std::array<core::Vec2, 6> two{core::Vec2{tail, 0.0f}, core::Vec2{tail, 1.0f},
                                            core::Vec2{head, 0.0f}, core::Vec2{tail, 1.0f},
                                            core::Vec2{head, 1.0f}, core::Vec2{head, 0.0f}};
        for (std::uint32_t corner = 0; corner < 6; ++corner) {
            corners[segment * 6 + corner] = two[corner];
        }
    }
    return corners;
}();
constexpr std::array<std::uint32_t, 6 * k_max_trail_points> k_trail_ribbon_indices = [] {
    std::array<std::uint32_t, 6 * k_max_trail_points> indices{};
    for (std::uint32_t index = 0; index < indices.size(); ++index) {
        indices[index] = index;
    }
    return indices;
}();

// Trail vertices one draw sends at most: whole segments of 6, within the frame's vertex memory.
constexpr std::size_t k_trail_vertices_per_draw = 6 * 1024;

static_assert(sizeof(TrailVertex) == 36);
static_assert(sizeof(SpriteInstance) == 64);
static_assert(sizeof(FrameUniforms) <= rhi::k_max_uniform_size);
static_assert(sizeof(FrameUniforms) == 512);

// The environment's texture slot (ADR 0040), and the sky's and bloom's constants.
constexpr std::uint32_t k_environment_slot = 7;
static_assert(k_environment_slot < rhi::k_texture_slots);

struct SkyConstants {
    std::array<Vec4, 4> clip_to_world;
    Vec4 eye;
    Vec4 environment;
    Vec4 to_sun;
    Vec4 sun_light;
};
static_assert(sizeof(SkyConstants) <= rhi::k_max_push_constant_size);

// The block of forward_hd's passes over the whole screen (ADR 0163), as screen.slang has it.
struct ScreenUniforms {
    Mat4 clip_to_world;
    Mat4 clip_to_last;
    // The camera's place and axes, and in w the near and far distances and half the projection's
    // scale across and up.
    Vec4 eye;
    Vec4 forward;
    Vec4 right;
    Vec4 up;
    // The scene's size, and the pass's target's.
    Vec4 size;
    // How far ambient occlusion reaches, its strength, and the frame's place in its noise's cycle.
    Vec4 occlusion;
    // 1 when there is a last frame to add to.
    Vec4 temporal;
    // Shadows by rays (ADR 0201), as screen.slang has them.
    Vec4 rays;
    std::array<Vec4, 6> ray_lamps{};
    Vec4 ray_lamp_offsets;
    // Reflections and light by rays (ADR 0202), as screen.slang has them.
    Vec4 bounces;
};
static_assert(sizeof(ScreenUniforms) <= rhi::k_max_uniform_size);

// Where forward_hd's shaders read what the first pass left, and the scene's image of the screen:
// ambient occlusion in the lit pass, and the frames before in the anti-aliasing's.
constexpr std::uint32_t k_motion_slot = 3;
constexpr std::uint32_t k_screen_slot = 8;
// Where its lit shaders read decals, the patterns lights shine through and the fog (ADR 0164,
// 0165).
constexpr std::uint32_t k_decal_color_slot = 9;
constexpr std::uint32_t k_decal_surface_slot = 10;
constexpr std::uint32_t k_pattern_slot = 11;
constexpr std::uint32_t k_fog_slot = 12;
// The light of rooms, and the last frame's picture (ADR 0187, 0188).
constexpr std::uint32_t k_room_slot = 13;
constexpr std::uint32_t k_last_scene_slot = 14;
static_assert(k_last_scene_slot < rhi::k_texture_slots);
// Motion and normals, and the frames added up: both need more than 8 bits.
constexpr rhi::TextureFormat k_motion_format = rhi::TextureFormat::Rgba16Float;
constexpr rhi::TextureFormat k_history_format = rhi::TextureFormat::Rgba16Float;
constexpr rhi::TextureFormat k_occlusion_format = rhi::TextureFormat::Rgba8Unorm;
// Where nothing is drawn, no motion is this large, by which hd_temporal.slang tells it.
constexpr float k_no_motion = 1000.0f;

// Crowds (ADR 0191): how many versions of a part are drawn, the full one included, how many cells a
// run of hd_crowd_compute.slang looks at, how many draws a run of hd_crowd_draws_compute.slang
// starts, and the most a frame has of draws and of copies chosen, over every view.
constexpr std::size_t k_crowd_versions = 4;
constexpr std::size_t k_crowd_cells_per_run = 28;
constexpr std::size_t k_crowd_draws_per_run = 31;
constexpr std::uint32_t k_most_crowd_draws = 1024;
constexpr std::uint32_t k_most_crowd_instances = 262144;

// As hd_crowd_compute.slang reads them.
struct CrowdUniforms {
    std::array<Vec4, 6> planes{};
    Vec4 eye;
    Vec4 ball;
    Vec4 simpler_from;
    std::array<std::uint32_t, k_crowd_versions> firsts{};
    std::array<std::uint32_t, k_crowd_versions> rooms{};
    std::array<std::uint32_t, 4> run{};
    Vec4 base_color;
    Vec4 material;
    Vec4 emissive;
    Vec4 values;
    Vec4 more;
    // Pairs of a cell's first copy and how many it has.
    std::array<std::array<std::uint32_t, 2>, k_crowd_cells_per_run> cells{};
};
static_assert(sizeof(CrowdUniforms) <= rhi::k_max_uniform_size);
// As water.slang reads them.
constexpr std::uint32_t k_water_grid_cells = 128;
struct WaterUniforms {
    Vec4 middle;
    Vec4 axis;
    Vec4 color;
    Vec4 surface;
    Vec4 drift;
    Vec4 forward;
    Vec4 screen;
    std::array<Vec4, k_most_water_waves> waves{};
};

// As hd_crowd_draws_compute.slang does.
struct CrowdDrawUniforms {
    std::array<std::array<std::uint32_t, 4>, k_crowd_draws_per_run> draws{};
    std::array<std::uint32_t, 4> count{};
};
static_assert(sizeof(CrowdDrawUniforms) <= rhi::k_max_uniform_size);

// The fog's boxes, as fog_volume.slang has them (ADR 0164): 160x90, 64 deep, in 8 rows of 8 slices.
constexpr platform::SurfaceSize k_fog_boxes_size{160 * 8, 90 * 8};
constexpr rhi::TextureFormat k_fog_format = rhi::TextureFormat::Rgba16Float;
// How much of a box's light is the frames' before.
constexpr float k_fog_kept = 0.9f;
// How many places may have fog of their own (ADR 0186), and after how many of the fog's patches
// they come again, as fog_patches.slang has it.
constexpr std::size_t k_max_fog_patches = 32;
constexpr float k_fog_repeats = 256.0f;

// The block of the passes that fill them, as fog_boxes.slang has it.
struct FogUniforms {
    Mat4 clip_to_world;
    Mat4 world_to_last;
    // The camera's forward direction, and how far the boxes reach along it.
    Vec4 forward;
    // Where in each box this frame looks, and how much of the last one's light it keeps.
    Vec4 place;
    // How much light the fog sends on, how much of it goes straight on, and whether there are
    // lamps.
    Vec4 scattering;
    // How far the fog's patches have drifted, and 1 over their size.
    Vec4 drift;
    // How much it gathers in them, and how many places have fog of their own, which follow.
    Vec4 gathers;
    struct Patch {
        std::array<Vec4, 3> to_box;
        Vec4 color;
        Vec4 shape;
        Vec4 drift;
    };
    std::array<Patch, k_max_fog_patches> patches;
};
static_assert(sizeof(FogUniforms) <= rhi::k_max_draw_uniform_size);

// The pictures that lights shine through, in one texture (ADR 0165), as shadows.slang has them:
// four across and four down.
constexpr std::uint32_t k_patterns_across = 4;
constexpr std::uint32_t k_pattern_size = 256;
constexpr std::size_t k_max_patterns = std::size_t{k_patterns_across} * k_patterns_across;
constexpr rhi::TextureFormat k_pattern_format = rhi::TextureFormat::Rgba16Float;

// One decal, as hd_decal_color.slang reads it per instance (ADR 0165).
struct DecalInstance {
    std::array<Vec4, 3> to_world;
    std::array<Vec4, 3> to_box;
    Vec4 color;
    // Its roughness, how strongly its normals tilt the surface, and the cosines of the angles at
    // which it has faded away and starts to.
    Vec4 look;
};
constexpr std::size_t k_max_decals = 1024;
constexpr rhi::TextureFormat k_decal_format = rhi::TextureFormat::Rgba16Float;

// The box around a decal, whose far faces are drawn, so that it shows from inside it too.
constexpr std::array<Vec3, 8> k_box_corners{Vec3{-0.5f, -0.5f, -0.5f}, Vec3{0.5f, -0.5f, -0.5f},
                                            Vec3{0.5f, 0.5f, -0.5f},   Vec3{-0.5f, 0.5f, -0.5f},
                                            Vec3{-0.5f, -0.5f, 0.5f},  Vec3{0.5f, -0.5f, 0.5f},
                                            Vec3{0.5f, 0.5f, 0.5f},    Vec3{-0.5f, 0.5f, 0.5f}};
constexpr std::array<std::uint32_t, 36> k_box_indices{4, 5, 6, 4, 6, 7, 1, 0, 3, 1, 3, 2,
                                                      5, 1, 2, 5, 2, 6, 0, 4, 7, 0, 7, 3,
                                                      7, 6, 2, 7, 2, 3, 0, 1, 5, 0, 5, 4};

// To how many lamps rays go: as many as the lit shaders' one image of the screen has room for
// beside the sun and ambient occlusion.
constexpr std::size_t k_ray_lamps = 2;
// Which rays hit a part, as ray_hits.slang has them: those toward lights, and those that look for
// what is seen (ADR 0202).
constexpr std::uint8_t k_ray_shadow_mask = 1;
constexpr std::uint8_t k_ray_sight_mask = 2;
// For how many frames the moved vertices of a character that no frame has are kept.
constexpr std::uint64_t k_moved_frames_kept = 120;
// What hd_skin_rays_compute.slang writes of a vertex, in bytes.
constexpr std::uint32_t k_moved_vertex_bytes = 48;

// How many frames of the light between surfaces add up: many where nothing changes, so that it
// stands still, and fewer while lights do, so that it follows them (ADR 0202).
constexpr float k_most_light_frames = 72.0f;
constexpr float k_fewest_light_frames = 20.0f;

// How many times the light between surfaces is smoothed, each twice as far apart (ADR 0202).
constexpr std::size_t k_smoothing_runs = 4;

constexpr platform::SurfaceSize half_size(platform::SurfaceSize size) {
    return {(size.width + 1) / 2, (size.height + 1) / 2};
}

// As hd_skin_rays_compute.slang reads it.
struct MoveUniforms {
    std::array<std::uint32_t, 4> counts{};
    std::array<Vec4, k_max_joints * 3> joints{};
};
static_assert(sizeof(MoveUniforms) <= rhi::k_max_draw_uniform_size);

// How many places in a pixel temporal anti-aliasing draws from before it starts again.
constexpr std::uint32_t k_jitter_cycle = 16;
// And at most, when an upscaler adds up a smaller scene's frames (ADR 0203).
constexpr std::uint32_t k_most_jitter_cycle = 128;
// A camera that moves farther than this from one frame to the next is taken to have cut elsewhere.
constexpr float k_jump_meters = 10.0f;

// The n-th number of Halton's sequence in a base: spread evenly from 0 to 1, however many are
// taken.
float halton(std::uint32_t index, std::uint32_t base) {
    float value = 0.0f;
    float share = 1.0f;
    for (std::uint32_t rest = index + 1; rest > 0; rest /= base) {
        share /= static_cast<float>(base);
        value += share * static_cast<float>(rest % base);
    }
    return value;
}

// A view-projection whose picture is moved by this much of clip space.
Mat4 moved_on_screen(Mat4 view_projection, core::Vec2 by) {
    for (Vec4& column : view_projection.columns) {
        column.x += by.x * column.w;
        column.y += by.y * column.w;
    }
    return view_projection;
}

struct BloomConstants {
    Vec4 settings;
};

// The most halvings bloom makes: each spreads the glow twice as wide.
constexpr std::size_t k_max_bloom_levels = 6;
static_assert(sizeof(InstanceData) == 160);

// How many instances one draw takes at most, so each call's data stays small.
constexpr std::size_t k_max_instances_per_draw = 1024;

// Covers the window, with texture coordinates from the top left, for the tone-mapping pass.
struct ScreenVertex {
    float position[2];
    float uv[2];
};

constexpr std::array<ScreenVertex, 3> k_screen_triangle{{
    {{-1.0f, -1.0f}, {0.0f, 1.0f}},
    {{3.0f, -1.0f}, {2.0f, 1.0f}},
    {{-1.0f, 3.0f}, {0.0f, -1.0f}},
}};

// The scene's depth, beside the HDR color target, and the shadow map's.
constexpr rhi::TextureFormat k_depth_format = rhi::TextureFormat::Depth32Float;
// What a frame with a color filter is drawn into, encoded as the window is (ADR 0103).
constexpr rhi::TextureFormat k_filter_format = rhi::TextureFormat::Rgba8Srgb;
// The scene's finished picture for an upscaler, whose colors the shader encodes (ADR 0167).
constexpr rhi::TextureFormat k_picture_format = rhi::TextureFormat::Rgba8Unorm;
constexpr std::uint32_t k_max_cascades = 4;
// Spot and point lights that cast shadows: at most, and unless the game says otherwise (ADR 0059,
// 0060). A spot's shadow is one view of the scene, a point light's six, one along each axis.
constexpr std::uint32_t k_max_spot_shadows = 8;
constexpr std::uint32_t k_default_spot_shadows = 4;
constexpr std::uint32_t k_max_point_shadows = 4;
constexpr std::uint32_t k_default_point_shadows = 2;
constexpr std::uint32_t k_point_faces = 6;

enum class ToneMapping : std::uint8_t { PbrNeutral, Clamp };

core::Error setting_error(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

// The lit shaders' inputs: the vertex's own.
constexpr std::array k_attributes{
    rhi::VertexAttribute{0, rhi::VertexFormat::Float3, offsetof(MeshVertex, position)},
    rhi::VertexAttribute{1, rhi::VertexFormat::Float3, offsetof(MeshVertex, normal)},
    rhi::VertexAttribute{2, rhi::VertexFormat::Float2, offsetof(MeshVertex, uv)},
    rhi::VertexAttribute{3, rhi::VertexFormat::Float4, offsetof(MeshVertex, tangent)},
};
// Each instance's model matrix, normals' matrix and material, after the vertex's own inputs.
constexpr std::size_t k_instance_vec4s = sizeof(InstanceData) / sizeof(Vec4);
constexpr std::array<rhi::VertexAttribute, k_instance_vec4s>
instance_attributes(std::uint32_t first_location, std::size_t count) {
    std::array<rhi::VertexAttribute, k_instance_vec4s> attributes{};
    for (std::size_t index = 0; index < count; ++index) {
        attributes[index] = rhi::VertexAttribute{first_location + static_cast<std::uint32_t>(index),
                                                 rhi::VertexFormat::Float4,
                                                 static_cast<std::uint32_t>(index * sizeof(Vec4))};
    }
    return attributes;
}
constexpr std::array k_instance_attributes = instance_attributes(4, k_instance_vec4s);
constexpr std::array k_shadow_instance_attributes = instance_attributes(1, 4);
// Skinned parts' vertices also have their joints and weights, after the instance's inputs.
constexpr std::array k_skinned_attributes{
    k_attributes[0],
    k_attributes[1],
    k_attributes[2],
    k_attributes[3],
    rhi::VertexAttribute{14, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, joints)},
    rhi::VertexAttribute{15, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, weights)},
};
// Other parts drawn with a game's material shader have their colors there (ADR 0143).
constexpr std::array k_colored_attributes{
    k_attributes[0],
    k_attributes[1],
    k_attributes[2],
    k_attributes[3],
    rhi::VertexAttribute{14, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, joints)},
};

std::string_view format_name(rhi::TextureFormat format) {
    switch (format) {
    case rhi::TextureFormat::Rg11B10Float:
        return "R11G11B10 float";
    case rhi::TextureFormat::Rgba16Float:
        return "RGBA16 float";
    default:
        return "another format";
    }
}

Vec4 extend(Vec3 v, float w) {
    return Vec4{v.x, v.y, v.z, w};
}

// A device object, destroyed with its owner.
template <typename Handle, void (rhi::Device::*Destroy)(Handle)> class Owned {
public:
    Owned() = default;
    Owned(rhi::Device& device, Handle handle) : m_device(&device), m_handle(handle) {}
    Owned(Owned&& other) noexcept
        : m_device(other.m_device), m_handle(std::exchange(other.m_handle, Handle{})) {}
    Owned& operator=(Owned&& other) noexcept {
        if (this != &other) {
            reset();
            m_device = other.m_device;
            m_handle = std::exchange(other.m_handle, Handle{});
        }
        return *this;
    }
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() {
        reset();
    }

    void reset() {
        if (m_handle.is_valid()) {
            (m_device->*Destroy)(m_handle);
            m_handle = {};
        }
    }

    [[nodiscard]] Handle get() const noexcept {
        return m_handle;
    }

    [[nodiscard]] bool exists() const noexcept {
        return m_handle.is_valid();
    }

private:
    rhi::Device* m_device = nullptr;
    Handle m_handle;
};

using OwnedTexture = Owned<rhi::TextureHandle, &rhi::Device::destroy_texture>;
using OwnedShader = Owned<rhi::ShaderHandle, &rhi::Device::destroy_shader>;
using OwnedPipeline = Owned<rhi::PipelineHandle, &rhi::Device::destroy_pipeline>;
using OwnedBuffer = Owned<rhi::BufferHandle, &rhi::Device::destroy_buffer>;

// The lights' texture: 256 texels across, of four floats each, and as many rows as fit the
// lights, the clusters and their lists (ADR 0037). Its first three texels describe the rest:
//
//   0: light count, clusters across, clusters down, depth slices
//   1: the camera's near plane, the slices' logarithmic scale, where the clusters and the lists
//      start
//   2: the camera's forward direction
//
// From texel 3, each light takes five: position and range; color times intensity, and 1 for a
// spot; the spot's direction and the cosine of its outer angle; the cosine of its inner one, 1 if
// it casts a shadow (ADR 0059, 0060), and how far to move a point along its normal for each meter
// from the light; and, read only for a light that casts a shadow, where its shadow is in the
// shadow map and its view's focal length, from which forward.slang works the view out (ADR 0076):
// a spot's square's top left corner and size, in texels, or for a point light the number of its
// first square among the point lights' ones, the top of their rows, and their size. Each cluster
// has two floats, where its list starts and how many lights it has, two clusters a texel, and the
// lists hold four light indices a texel.
constexpr std::uint32_t k_light_texture_width = 256;
constexpr std::uint32_t k_light_texture_height = 32;
constexpr std::uint32_t k_light_header_texels = 3;
constexpr std::uint32_t k_texels_per_light = 5;
// After forward_hd's lights, what room_light.slang and screen_reflections.slang read of each room
// with light of its own (ADR 0187) and of the last frame's picture (ADR 0188).
constexpr std::uint32_t k_most_rooms = 16;
constexpr std::uint32_t k_texels_per_room = 7;
constexpr std::uint32_t k_last_scene_texels = 6;
// Then the lamps that light what rays hit, the nearest this many, as ray_light.slang reads them
// (ADR 0202): how many, and three texels for each.
constexpr std::uint32_t k_most_bounce_lamps = 32;
constexpr std::uint32_t k_bounce_lamp_texels = 1 + k_most_bounce_lamps * 3;
// How many rows of rooms' light go to the graphics card in one frame: half a megabyte, as an
// update must fit Direct3D 12's upload chunks and Vulkan's memory for a frame.
constexpr std::uint32_t k_room_rows_a_frame = 128;
// Where forward.slang reads the lights: the slot the tone-mapping pass reads its input from, which
// the scene's pass doesn't use.
constexpr std::uint32_t k_light_slot = 1;
// Below the lights' rows, the same texture holds the frame's joints (ADR 0071): each skinned
// pose, three texels a joint, written once a frame for every pass to read. Room for this many
// joints unless `renderer.max_skinned_joints` says otherwise.
constexpr std::uint32_t k_default_skinned_joints = 8192;
// At most 192 rows of joints, 768 KB a frame: an update must fit Direct3D 12's 1 MB upload
// chunks, and Vulkan's comes out of the frame's 4 MB of vertex memory.
constexpr std::uint32_t k_most_skinned_joints = 16384;
constexpr std::uint32_t k_texels_per_joint = 3;
constexpr std::uint32_t k_first_joint_texel = k_light_texture_width * k_light_texture_height;

// The rows that `joints` joints take.
constexpr std::uint32_t joint_rows(std::uint32_t joints) {
    return (joints * k_texels_per_joint + k_light_texture_width - 1) / k_light_texture_width;
}

#if defined(DREAM_SPRITES_RENDERER)
constexpr std::string_view k_module_name = "sprites";
constexpr std::uint32_t k_max_lights = 16;
constexpr std::array<std::uint32_t, 3> k_clusters{1, 1, 1};
constexpr bool k_sprites_only = true;
#elif defined(DREAM_FORWARD_PLUS)
constexpr std::string_view k_module_name = "forward_plus";
constexpr std::uint32_t k_max_lights = 256;
constexpr std::array<std::uint32_t, 3> k_clusters{16, 9, 24};
#elif defined(DREAM_FORWARD_HD)
constexpr std::string_view k_module_name = "forward_hd";
constexpr std::uint32_t k_max_lights = 256;
constexpr std::array<std::uint32_t, 3> k_clusters{16, 9, 24};
#else
constexpr std::string_view k_module_name = "forward";
constexpr std::uint32_t k_max_lights = 16;
constexpr std::array<std::uint32_t, 3> k_clusters{1, 1, 1};
#endif
#if !defined(DREAM_SPRITES_RENDERER)
constexpr bool k_sprites_only = false;
#endif
#if defined(DREAM_FORWARD_HD)
constexpr bool k_hd = true;
// The renderer's own versions of the lit shaders.
constexpr std::string_view k_lit_shaders = "hd_";
#else
constexpr bool k_hd = false;
constexpr std::string_view k_lit_shaders = "";
#endif
// forward_hd draws again what its first pass left the depth of (ADR 0163): a few of the smallest
// steps nearer, so that all of it passes. The graphics card takes them off after it has cut
// triangles at the view's edges. Done in the vertex shader, the two passes' triangles would be cut
// differently, and a large floor, whose corners are far behind the camera, would vanish at some
// angles.
constexpr float k_lit_depth_bias = k_hd ? -8.0f : 0.0f;

// The lights' texture's rows with room for `joints` joints below the lights, and for forward_hd,
// those joints a frame ago below them (ADR 0163).
constexpr std::uint32_t light_texture_rows(std::uint32_t joints) {
    return k_light_texture_height + joint_rows(joints) * (k_hd ? 2 : 1);
}
// Where the rooms' texels start. room_light.slang has it too.
constexpr std::uint32_t k_first_room_texel =
    k_light_header_texels + k_max_lights * k_texels_per_light;
static_assert(!k_hd || k_first_room_texel == 1283);
constexpr std::uint32_t k_first_cluster_texel =
    k_first_room_texel +
    (k_hd ? k_most_rooms * k_texels_per_room + k_last_scene_texels + k_bounce_lamp_texels : 0);
static_assert(k_first_cluster_texel + (k_clusters[0] * k_clusters[1] * k_clusters[2] + 1) / 2 <
              k_light_texture_width * k_light_texture_height);

// What the project's [renderer] table and the device choose (ADR 0028, 0029).
struct Settings {
    std::optional<rhi::TextureFormat> hdr_format;
    ToneMapping tone_mapping = ToneMapping::PbrNeutral;
    float exposure = 1.0f;
    std::uint32_t shadow_resolution = 0;
    std::uint32_t shadow_cascades = 0;
    float shadow_distance = 40.0f;
    // How much of each cascade's range, at its far end, blends into the next one's shadows.
    float shadow_blend = 0.1f;
    // At most this many spot lights cast shadows, the nearest that ask to, each into a square of
    // this size in a row below the cascades (ADR 0059). 0 without shadows.
    std::uint32_t spot_shadows = 0;
    std::uint32_t spot_shadow_resolution = 0;
    // The same for point lights, six squares each, below the spots' (ADR 0060).
    std::uint32_t point_shadows = 0;
    std::uint32_t point_shadow_resolution = 0;
    // Whether spot and point lights' shadows are kept from frame to frame while nothing they see
    // changes, instead of drawn again (ADR 0061).
    bool shadow_cache = true;
    // Whether they are kept even in frames that draw the sun's cascades anyway. Not on phones,
    // whose GPUs then load the whole map instead of clearing it, which cost a Mali-G76 more than
    // drawing the lights' squares again saved.
    bool keep_beside_cascades = true;
    // How many filtered samples a pixel takes of a spot or point light's shadow: 9, 4 or 1. Fewer
    // on phones, where reading the maps is most of what lights' shadows cost (ADR 0062).
    std::uint32_t light_shadow_samples = 9;
    // The same for the sun's shadow. Fewer on phones, where the filter's code costs a Mali GPU's
    // every pixel (ADR 0077).
    std::uint32_t sun_shadow_samples = 9;
    bool culling = true;
    // How many pixels a simpler version of a part may stray on screen; 0 always draws the full one.
    float lod_error = 1.0f;
    // At most this many point and spot lights, the nearest, up to the module's own limit.
    std::uint32_t max_lights = k_max_lights;
    // Room for this many joints of skinned parts a frame, over every character (ADR 0071).
    std::uint32_t max_skinned_joints = k_default_skinned_joints;
    // Glow around light brighter than the threshold, in HDR only (ADR 0040).
    bool bloom = true;
    float bloom_intensity = 0.6f;
    float bloom_threshold = 1.0f;
    // How far before a surface particles fade out, in meters, in HDR only; 0 draws them with hard
    // edges where they cross it. Phones default to 0 (ADR 0058).
    float soft_particles = 0.5f;
    // The scene's size against the window's, which only a lowered quality changes (ADR 0105).
    float render_scale = 1.0f;
    // Only 'forward_hd' has these, and only with HDR (ADR 0163).
    bool ambient_occlusion = k_hd;
    // In meters, and as a power of the light let through.
    float occlusion_radius = 0.6f;
    float occlusion_strength = 1.0f;
    bool temporal = k_hd;
    // Whether frames may have decals, and lights show in the fog (ADR 0164, 0165).
    bool decals = k_hd;
    bool volumetric_fog = k_hd;
    // Whether smooth surfaces mirror what is on screen, and how far they look for it, in meters
    // (ADR 0188).
    bool screen_reflections = false;
    float reflection_distance = 20.0f;
    // Room for the light of rooms, in rows of 4 KB, taken once there is any (ADR 0187).
    std::uint32_t baked_light_rows = 4096;
    // Multiplies how far crowds are drawn, which only a lowered quality changes (ADR 0191).
    float crowd_reach_scale = 1.0f;
    // Whether water mirrors what is on the screen, not only the sky and rooms (ADR 0193).
    bool water_reflections = true;
    // Whether detailed parts are drawn in clusters where the device can (ADR 0194).
    bool mesh_shaders = true;
    // Whether rays find the shadows of the sun and the nearest lamps, when the project lists a ray
    // scene that the device can make; the sun's size in degrees; the lamps' radius in meters; and
    // how many rays a pixel sends to each (ADR 0201).
    bool ray_shadows = k_hd;
    float ray_sun_size = 0.53f;
    float ray_lamp_radius = 0.04f;
    std::uint32_t ray_samples = 2;
    // Whether rays find what smooth surfaces mirror, up to how rough ones, and the light that goes
    // from surface to surface, and how many a pixel sends for that (ADR 0202).
    bool ray_reflections = k_hd;
    float ray_reflection_roughness = 0.5f;
    bool ray_light = k_hd;
    // Shows the pictures made between frames in the place of the frames, to look at what they are
    // like, and for tests (ADR 0204).
    bool only_generated = false;
    // Whether the player's quality has pictures made between frames.
    bool generates = true;
    std::uint32_t ray_light_samples = 2;

    // Whether rays bring back what they hit, rather than only whether they hit.
    [[nodiscard]] bool ray_bounces() const {
        return ray_reflections || ray_light;
    }
};

core::Result<Settings> read_settings(const core::Config& config, const rhi::Device& device) {
    Settings settings;

    const std::string_view hdr = config.get_string("renderer.hdr").value_or("auto");
    const auto usable = [&](rhi::TextureFormat format) {
        return device.supports_render_target(format) && device.supports_render_target(k_depth_format);
    };
    if (hdr == "auto") {
        // R11G11B10 takes half the bandwidth of RGBA16, which matters most on phones.
        for (const rhi::TextureFormat format :
             {rhi::TextureFormat::Rg11B10Float, rhi::TextureFormat::Rgba16Float}) {
            if (usable(format)) {
                settings.hdr_format = format;
                break;
            }
        }
    } else if (hdr == "r11g11b10" || hdr == "rgba16f") {
        const rhi::TextureFormat format = hdr == "r11g11b10" ? rhi::TextureFormat::Rg11B10Float
                                                             : rhi::TextureFormat::Rgba16Float;
        if (usable(format)) {
            settings.hdr_format = format;
        } else {
            DREAM_LOG_WARNING("The graphics device can't draw into the format renderer.hdr asks "
                              "for, so the scene is drawn without HDR");
        }
    } else if (hdr != "off") {
        return setting_error(std::format("Setting 'renderer.hdr' must be \"auto\", "
                                         "\"r11g11b10\", \"rgba16f\" or \"off\", not \"{}\"",
                                         hdr));
    }

    const std::string_view tone_mapping =
        config.get_string("renderer.tone_mapping").value_or("neutral");
    if (tone_mapping == "neutral") {
        settings.tone_mapping = ToneMapping::PbrNeutral;
    } else if (tone_mapping == "none") {
        settings.tone_mapping = ToneMapping::Clamp;
    } else {
        return setting_error(std::format("Setting 'renderer.tone_mapping' must be \"neutral\" or "
                                         "\"none\", not \"{}\"",
                                         tone_mapping));
    }

    const double exposure = config.get_float("renderer.exposure").value_or(1.0);
    if (!(exposure > 0.0 && exposure <= 1000.0)) {
        return setting_error(std::format("Setting 'renderer.exposure' must be above 0 and at most "
                                         "1000, not {}",
                                         exposure));
    }
    settings.exposure = static_cast<float>(exposure);

    // Shadows, per device unless the game says otherwise.
#if defined(__ANDROID__)
    constexpr std::uint32_t k_default_shadow_resolution = 1024;
    constexpr std::uint32_t k_default_cascades = 3;
    constexpr std::uint32_t k_default_spot_resolution = 512;
    constexpr std::uint32_t k_default_point_resolution = 256;
    constexpr bool k_phone = true;
#else
    constexpr std::uint32_t k_default_shadow_resolution = 2048;
    constexpr std::uint32_t k_default_cascades = 4;
    constexpr std::uint32_t k_default_spot_resolution = 1024;
    constexpr std::uint32_t k_default_point_resolution = 512;
    constexpr bool k_phone = false;
#endif
    const std::int64_t cascades = config.get_int("renderer.shadows.cascades").value_or(0);
    if (cascades < 0 || cascades > k_max_cascades) {
        return setting_error(std::format("Setting 'renderer.shadows.cascades' must be from 0 to {}, "
                                         "not {}",
                                         k_max_cascades, cascades));
    }
    settings.shadow_cascades =
        cascades != 0 ? static_cast<std::uint32_t>(cascades) : k_default_cascades;
    const bool depth_targets = device.supports_render_target(k_depth_format);
    const std::string_view shadows = config.get_string("renderer.shadows.mode").value_or("auto");
    const std::int64_t resolution = config.get_int("renderer.shadows.resolution").value_or(0);
    if (resolution != 0 && (resolution < 256 || resolution > 8192)) {
        return setting_error(std::format("Setting 'renderer.shadows.resolution' must be 0 or from "
                                         "256 to 8192, not {}",
                                         resolution));
    }
    const auto chosen_resolution = resolution != 0 ? static_cast<std::uint32_t>(resolution)
                                                   : k_default_shadow_resolution;
    if (shadows == "auto") {
        // A phone with less than 4 GB has one of the weakest GPUs, where shadows cost too much.
        bool capable = depth_targets;
        if constexpr (k_phone) {
            if (capable) {
                const std::optional<core::SystemMemory> memory = core::system_memory();
                constexpr std::uint64_t k_enough = std::uint64_t{4} * 1000 * 1000 * 1000;
                capable = memory.has_value() && memory->total_physical_bytes >= k_enough;
            }
        }
        settings.shadow_resolution = capable ? chosen_resolution : 0;
    } else if (shadows == "on") {
        if (depth_targets) {
            settings.shadow_resolution = chosen_resolution;
        } else {
            DREAM_LOG_WARNING("The graphics device can't draw depth targets, so there are no "
                              "shadows");
        }
    } else if (shadows != "off") {
        return setting_error(std::format("Setting 'renderer.shadows.mode' must be \"auto\", "
                                         "\"on\" or \"off\", not \"{}\"",
                                         shadows));
    }
    const double distance = config.get_float("renderer.shadows.distance").value_or(40.0);
    if (!(distance >= 1.0 && distance <= 10000.0)) {
        return setting_error(std::format("Setting 'renderer.shadows.distance' must be from 1 to "
                                         "10000, not {}",
                                         distance));
    }
    settings.shadow_distance = static_cast<float>(distance);
    const double blend = config.get_float("renderer.shadows.blend").value_or(0.1);
    if (!(blend >= 0.0 && blend <= 0.5)) {
        return setting_error(std::format("Setting 'renderer.shadows.blend' must be from 0 to 0.5, "
                                         "not {}",
                                         blend));
    }
    settings.shadow_blend = static_cast<float>(blend);
    const std::optional<std::int64_t> spot_lights =
        config.get_int("renderer.shadows.spot_lights");
    if (config.contains("renderer.shadows.spot_lights") &&
        (!spot_lights.has_value() || *spot_lights < 0 || *spot_lights > k_max_spot_shadows)) {
        return setting_error(std::format("Setting 'renderer.shadows.spot_lights' must be a whole "
                                         "number from 0 to {}",
                                         k_max_spot_shadows));
    }
    settings.spot_shadows =
        static_cast<std::uint32_t>(spot_lights.value_or(k_default_spot_shadows));
    const std::optional<std::int64_t> spot_resolution =
        config.get_int("renderer.shadows.spot_resolution");
    if (config.contains("renderer.shadows.spot_resolution") &&
        (!spot_resolution.has_value() ||
         (*spot_resolution != 0 && (*spot_resolution < 128 || *spot_resolution > 4096)))) {
        return setting_error("Setting 'renderer.shadows.spot_resolution' must be 0 or a whole "
                             "number from 128 to 4096");
    }
    settings.spot_shadow_resolution = spot_resolution.value_or(0) != 0
                                          ? static_cast<std::uint32_t>(*spot_resolution)
                                          : k_default_spot_resolution;
    const std::optional<std::int64_t> point_lights =
        config.get_int("renderer.shadows.point_lights");
    if (config.contains("renderer.shadows.point_lights") &&
        (!point_lights.has_value() || *point_lights < 0 || *point_lights > k_max_point_shadows)) {
        return setting_error(std::format("Setting 'renderer.shadows.point_lights' must be a whole "
                                         "number from 0 to {}",
                                         k_max_point_shadows));
    }
    settings.point_shadows =
        static_cast<std::uint32_t>(point_lights.value_or(k_default_point_shadows));
    const std::optional<std::int64_t> point_resolution =
        config.get_int("renderer.shadows.point_resolution");
    if (config.contains("renderer.shadows.point_resolution") &&
        (!point_resolution.has_value() ||
         (*point_resolution != 0 && (*point_resolution < 64 || *point_resolution > 2048)))) {
        return setting_error("Setting 'renderer.shadows.point_resolution' must be 0 or a whole "
                             "number from 64 to 2048");
    }
    settings.point_shadow_resolution = point_resolution.value_or(0) != 0
                                           ? static_cast<std::uint32_t>(*point_resolution)
                                           : k_default_point_resolution;

    const double lod_error = config.get_float("renderer.lod_error").value_or(1.0);
    if (!(lod_error >= 0.0 && lod_error <= 100.0)) {
        return setting_error(std::format("Setting 'renderer.lod_error' must be from 0 to 100, "
                                         "not {}",
                                         lod_error));
    }
    settings.lod_error = static_cast<float>(lod_error);

    if (const std::optional<bool> culling = config.get_bool("renderer.culling")) {
        settings.culling = *culling;
    } else if (config.contains("renderer.culling")) {
        return setting_error("Setting 'renderer.culling' must be true or false");
    }
    if (settings.shadow_resolution == 0) {
        settings.shadow_cascades = 0;
        settings.spot_shadows = 0;
        settings.point_shadows = 0;
    }
    if (settings.spot_shadows == 0) {
        settings.spot_shadow_resolution = 0;
    }
    if (settings.point_shadows == 0) {
        settings.point_shadow_resolution = 0;
    }
    settings.keep_beside_cascades = !k_phone;
    const std::optional<std::int64_t> samples = config.get_int("renderer.shadows.light_samples");
    if (config.contains("renderer.shadows.light_samples") &&
        (!samples.has_value() || (*samples != 1 && *samples != 4 && *samples != 9))) {
        return setting_error("Setting 'renderer.shadows.light_samples' must be 1, 4 or 9");
    }
    settings.light_shadow_samples =
        static_cast<std::uint32_t>(samples.value_or(k_phone ? 4 : 9));
    const std::optional<std::int64_t> sun_samples = config.get_int("renderer.shadows.sun_samples");
    if (config.contains("renderer.shadows.sun_samples") &&
        (!sun_samples.has_value() ||
         (*sun_samples != 1 && *sun_samples != 4 && *sun_samples != 9))) {
        return setting_error("Setting 'renderer.shadows.sun_samples' must be 1, 4 or 9");
    }
    settings.sun_shadow_samples =
        static_cast<std::uint32_t>(sun_samples.value_or(k_phone ? 4 : 9));
    if (const std::optional<bool> keep = config.get_bool("renderer.shadows.keep_unchanged")) {
        settings.shadow_cache = *keep;
    } else if (config.contains("renderer.shadows.keep_unchanged")) {
        return setting_error("Setting 'renderer.shadows.keep_unchanged' must be true or false");
    }
    if (config.contains("renderer.max_lights")) {
        const std::optional<std::int64_t> max_lights = config.get_int("renderer.max_lights");
        if (!max_lights.has_value() || *max_lights < 0 ||
            *max_lights > static_cast<std::int64_t>(k_max_lights)) {
            return setting_error(std::format("Setting 'renderer.max_lights' must be from 0 to {} "
                                             "for the {} renderer",
                                             k_max_lights, k_module_name));
        }
        settings.max_lights = static_cast<std::uint32_t>(*max_lights);
    }
    if (config.contains("renderer.max_skinned_joints")) {
        const std::optional<std::int64_t> joints = config.get_int("renderer.max_skinned_joints");
        if (!joints.has_value() || *joints < static_cast<std::int64_t>(renderer::k_max_joints) ||
            *joints > static_cast<std::int64_t>(k_most_skinned_joints)) {
            return setting_error(std::format("Setting 'renderer.max_skinned_joints' must be from "
                                             "{} to {}",
                                             renderer::k_max_joints, k_most_skinned_joints));
        }
        settings.max_skinned_joints = static_cast<std::uint32_t>(*joints);
    }
    if (const std::optional<bool> bloom = config.get_bool("renderer.bloom")) {
        settings.bloom = *bloom;
    } else if (config.contains("renderer.bloom")) {
        return setting_error("Setting 'renderer.bloom' must be true or false");
    }
    const double intensity =
        config.get_float("renderer.bloom_intensity").value_or(settings.bloom_intensity);
    if (!(intensity >= 0.0 && intensity <= 10.0)) {
        return setting_error("Setting 'renderer.bloom_intensity' must be from 0 to 10");
    }
    settings.bloom_intensity = static_cast<float>(intensity);
    const double threshold =
        config.get_float("renderer.bloom_threshold").value_or(settings.bloom_threshold);
    if (!(threshold >= 0.0 && threshold <= 100.0)) {
        return setting_error("Setting 'renderer.bloom_threshold' must be from 0 to 100");
    }
    settings.bloom_threshold = static_cast<float>(threshold);
    const std::optional<double> soft_setting = config.get_float("renderer.soft_particles");
    if (!soft_setting.has_value() && config.contains("renderer.soft_particles")) {
        return setting_error("Setting 'renderer.soft_particles' must be a number of meters");
    }
    // Off by default on phones: their second pass reads and writes the whole HDR image again,
    // which cost a Mali-G76 2.3 ms a frame, against 0.17 ms on an Xclipse 550 (ADR 0058).
    const double soft = soft_setting.value_or(k_phone ? 0.0 : settings.soft_particles);
    if (!(soft >= 0.0 && soft <= 100.0)) {
        return setting_error("Setting 'renderer.soft_particles' must be from 0 to 100 meters");
    }
    settings.soft_particles = static_cast<float>(soft);
    if constexpr (k_hd) {
        if (const std::optional<bool> on = config.get_bool("renderer.ambient_occlusion")) {
            settings.ambient_occlusion = *on;
        } else if (config.contains("renderer.ambient_occlusion")) {
            return setting_error("Setting 'renderer.ambient_occlusion' must be true or false");
        }
        const double radius = config.get_float("renderer.ambient_occlusion_radius")
                                  .value_or(settings.occlusion_radius);
        if (!(radius >= 0.01 && radius <= 10.0)) {
            return setting_error(
                "Setting 'renderer.ambient_occlusion_radius' must be from 0.01 to 10 meters");
        }
        settings.occlusion_radius = static_cast<float>(radius);
        const double strength = config.get_float("renderer.ambient_occlusion_strength")
                                    .value_or(settings.occlusion_strength);
        if (!(strength >= 0.0 && strength <= 4.0)) {
            return setting_error(
                "Setting 'renderer.ambient_occlusion_strength' must be from 0 to 4");
        }
        settings.occlusion_strength = static_cast<float>(strength);
        const std::string_view anti_aliasing =
            config.get_string("renderer.anti_aliasing").value_or("temporal");
        if (anti_aliasing != "temporal" && anti_aliasing != "none") {
            return setting_error(
                std::format("Setting 'renderer.anti_aliasing' must be \"temporal\" "
                            "or \"none\", not \"{}\"",
                            anti_aliasing));
        }
        settings.temporal = anti_aliasing == "temporal";
        for (const auto& [name, setting] :
             {std::pair{"renderer.decals", &settings.decals},
              std::pair{"renderer.screen_reflections", &settings.screen_reflections},
              std::pair{"renderer.water_reflections", &settings.water_reflections},
              std::pair{"renderer.mesh_shaders", &settings.mesh_shaders},
              std::pair{"renderer.ray_traced_shadows", &settings.ray_shadows},
              std::pair{"renderer.ray_traced_reflections", &settings.ray_reflections},
              std::pair{"renderer.ray_traced_light", &settings.ray_light},
              std::pair{"renderer.only_generated_frames", &settings.only_generated},
              std::pair{"renderer.volumetric_fog", &settings.volumetric_fog}}) {
            if (const std::optional<bool> on = config.get_bool(name)) {
                *setting = *on;
            } else if (config.contains(name)) {
                return setting_error(std::format("Setting '{}' must be true or false", name));
            }
        }
        const double looks_to = config.get_float("renderer.screen_reflection_distance")
                                    .value_or(settings.reflection_distance);
        if (!(looks_to >= 1.0 && looks_to <= 1000.0)) {
            return setting_error(
                "Setting 'renderer.screen_reflection_distance' must be from 1 to 1000 meters");
        }
        settings.reflection_distance = static_cast<float>(looks_to);
        const double sun_size =
            config.get_float("renderer.ray_traced_sun_size").value_or(settings.ray_sun_size);
        if (!(sun_size >= 0.0 && sun_size <= 20.0)) {
            return setting_error(
                "Setting 'renderer.ray_traced_sun_size' must be from 0 to 20 degrees");
        }
        settings.ray_sun_size = static_cast<float>(sun_size);
        const double lamp_radius =
            config.get_float("renderer.ray_traced_lamp_radius").value_or(settings.ray_lamp_radius);
        if (!(lamp_radius >= 0.0 && lamp_radius <= 10.0)) {
            return setting_error(
                "Setting 'renderer.ray_traced_lamp_radius' must be from 0 to 10 meters");
        }
        settings.ray_lamp_radius = static_cast<float>(lamp_radius);
        const std::int64_t rays =
            config.get_int("renderer.ray_traced_shadow_rays").value_or(settings.ray_samples);
        if (!(rays >= 1 && rays <= 16)) {
            return setting_error("Setting 'renderer.ray_traced_shadow_rays' must be from 1 to 16");
        }
        settings.ray_samples = static_cast<std::uint32_t>(rays);
        const double mirrors = config.get_float("renderer.ray_traced_reflection_roughness")
                                   .value_or(settings.ray_reflection_roughness);
        if (!(mirrors >= 0.05 && mirrors <= 1.0)) {
            return setting_error(
                "Setting 'renderer.ray_traced_reflection_roughness' must be from 0.05 to 1");
        }
        settings.ray_reflection_roughness = static_cast<float>(mirrors);
        const std::int64_t light_rays =
            config.get_int("renderer.ray_traced_light_rays").value_or(settings.ray_light_samples);
        if (!(light_rays >= 1 && light_rays <= 8)) {
            return setting_error("Setting 'renderer.ray_traced_light_rays' must be from 1 to 8");
        }
        settings.ray_light_samples = static_cast<std::uint32_t>(light_rays);
        const std::int64_t rows =
            config.get_int("renderer.baked_light_rows").value_or(settings.baked_light_rows);
        if (!(rows >= 256 && rows <= 16384)) {
            return setting_error("Setting 'renderer.baked_light_rows' must be from 256 to 16384");
        }
        settings.baked_light_rows = static_cast<std::uint32_t>(rows);
        if (!(settings.hdr_format.has_value() && usable(k_motion_format))) {
            DREAM_LOG_WARNING("The graphics device can't draw what ambient occlusion, temporal "
                              "anti-aliasing, decals and light in fog need, so the scene is drawn "
                              "without them");
            settings.temporal = false;
            settings.ambient_occlusion = false;
            settings.decals = false;
            settings.volumetric_fog = false;
            settings.screen_reflections = false;
            settings.ray_shadows = false;
            settings.ray_reflections = false;
            settings.ray_light = false;
        }
    }
    if (!settings.hdr_format.has_value()) {
        settings.bloom = false;
        settings.soft_particles = 0.0f;
    }
    return settings;
}

// The project's settings lowered to `quality` (ADR 0105). Unused by the sprites renderer, whose
// set_quality changes nothing.
[[maybe_unused]] Settings lowered(const Settings& project, const Quality& quality) {
    Settings settings = project;
    settings.shadow_resolution =
        std::min(project.shadow_resolution, quality.max_shadow_resolution);
    settings.shadow_cascades =
        std::min(project.shadow_cascades, std::max(quality.max_shadow_cascades, 1u));
    settings.spot_shadows = std::min(project.spot_shadows, quality.max_shadowed_lights);
    settings.point_shadows = std::min(project.point_shadows, quality.max_shadowed_lights);
    settings.spot_shadow_resolution =
        std::min(project.spot_shadow_resolution, quality.max_shadow_resolution / 2);
    settings.point_shadow_resolution =
        std::min(project.point_shadow_resolution, quality.max_shadow_resolution / 4);
    // As read_settings leaves them where there is nothing to draw.
    if (settings.shadow_resolution == 0) {
        settings.shadow_cascades = 0;
        settings.spot_shadows = 0;
        settings.point_shadows = 0;
    }
    if (settings.spot_shadows == 0) {
        settings.spot_shadow_resolution = 0;
    }
    if (settings.point_shadows == 0) {
        settings.point_shadow_resolution = 0;
    }
    settings.sun_shadow_samples =
        std::min(project.sun_shadow_samples, std::max(quality.max_shadow_samples, 1u));
    settings.light_shadow_samples =
        std::min(project.light_shadow_samples, std::max(quality.max_shadow_samples, 1u));
    settings.bloom = project.bloom && quality.bloom;
    settings.soft_particles = quality.soft_particles ? project.soft_particles : 0.0f;
    settings.lod_error = project.lod_error * std::max(quality.lod_error_scale, 0.0f);
    settings.render_scale = std::clamp(quality.render_scale, 0.25f, 1.0f);
    settings.crowd_reach_scale = std::max(quality.crowd_reach_scale, 0.0f);
    settings.ambient_occlusion = project.ambient_occlusion && quality.ambient_occlusion;
    settings.temporal = project.temporal && quality.temporal_anti_aliasing;
    settings.volumetric_fog = project.volumetric_fog && quality.volumetric_fog;
    settings.screen_reflections = project.screen_reflections && quality.screen_reflections;
    settings.water_reflections = project.water_reflections && quality.screen_reflections;
    settings.ray_shadows = project.ray_shadows && quality.ray_traced_shadows;
    settings.ray_reflections = project.ray_reflections && quality.ray_traced_reflections;
    settings.ray_light = project.ray_light && quality.ray_traced_light;
    settings.generates = quality.frame_generation;
    return settings;
}

// Where each part of the shadow map lies, in texels from its top left: the sun's cascades two
// across, then two down; below them the spot lights' squares, as many to a row as fit; and below
// those the point lights', six each (ADR 0029, 0059, 0060). Shaders read one shadow texture, so
// they all share it.
struct ShadowAtlas {
    std::uint32_t cascade_size = 0;
    std::uint32_t cascades = 0;
    std::uint32_t spot_size = 0;
    std::uint32_t spots = 0;
    std::uint32_t point_size = 0;
    std::uint32_t points = 0;

    friend bool operator==(const ShadowAtlas&, const ShadowAtlas&) = default;

    [[nodiscard]] std::uint32_t cascades_height() const {
        return cascade_size * (cascades > 2 ? 2 : 1);
    }
    [[nodiscard]] std::uint32_t width() const {
        return std::max({cascade_size * (cascades > 1 ? 2 : 1), spot_size, point_size});
    }
    [[nodiscard]] std::uint32_t spots_per_row() const {
        return spot_size > 0 ? width() / spot_size : 1;
    }
    [[nodiscard]] std::uint32_t spots_height() const {
        return (spots + spots_per_row() - 1) / spots_per_row() * spot_size;
    }
    [[nodiscard]] std::uint32_t faces_per_row() const {
        return point_size > 0 ? width() / point_size : 1;
    }
    [[nodiscard]] std::uint32_t height() const {
        const std::uint32_t faces = points * k_point_faces;
        return cascades_height() + spots_height() +
               (faces + faces_per_row() - 1) / faces_per_row() * point_size;
    }
    [[nodiscard]] rhi::ScissorRect cascade(std::uint32_t index) const {
        return rhi::ScissorRect{.x = static_cast<std::int32_t>(index % 2 * cascade_size),
                                .y = static_cast<std::int32_t>(index / 2 * cascade_size),
                                .width = cascade_size,
                                .height = cascade_size};
    }
    [[nodiscard]] rhi::ScissorRect spot(std::uint32_t index) const {
        return rhi::ScissorRect{
            .x = static_cast<std::int32_t>(index % spots_per_row() * spot_size),
            .y = static_cast<std::int32_t>(cascades_height() + index / spots_per_row() * spot_size),
            .width = spot_size,
            .height = spot_size};
    }
    // Face `face` of point light shadow `index`.
    [[nodiscard]] rhi::ScissorRect point_face(std::uint32_t index, std::uint32_t face) const {
        const std::uint32_t square = index * k_point_faces + face;
        return rhi::ScissorRect{
            .x = static_cast<std::int32_t>(square % faces_per_row() * point_size),
            .y = static_cast<std::int32_t>(cascades_height() + spots_height() +
                                           square / faces_per_row() * point_size),
            .width = point_size,
            .height = point_size};
    }
    // `view_projection` squeezed into `cell` of clip space, so what it sees lands there.
    [[nodiscard]] Mat4 into(const rhi::ScissorRect& cell, const Mat4& view_projection) const {
        const auto across = static_cast<float>(width());
        const auto down = static_cast<float>(height());
        const float scale_x = static_cast<float>(cell.width) / across;
        const float scale_y = static_cast<float>(cell.height) / down;
        const float offset_x = -1.0f + (2.0f * static_cast<float>(cell.x) +
                                        static_cast<float>(cell.width)) / across;
        const float offset_y = 1.0f - (2.0f * static_cast<float>(cell.y) +
                                       static_cast<float>(cell.height)) / down;
        return core::translation(Vec3{offset_x, offset_y, 0.0f}) *
               core::scaling(Vec3{scale_x, scale_y, 1.0f}) * view_projection;
    }
};

ShadowAtlas shadow_atlas(const Settings& settings) {
    return ShadowAtlas{.cascade_size = settings.shadow_resolution,
                       .cascades = settings.shadow_cascades,
                       .spot_size = settings.spot_shadow_resolution,
                       .spots = settings.spot_shadows,
                       .point_size = settings.point_shadow_resolution,
                       .points = settings.point_shadows};
}

// The depth, in clip space, at `distance` in front of the camera, as perspective() maps it.
float clip_depth(const View& camera, float distance) {
    const float near = camera.z_near;
    const float far = camera.z_far;
    const float clamped = std::clamp(distance, near, far);
    return far * (clamped - near) / (clamped * (far - near));
}

// The sun's view for one cascade: an orthographic box around the part of the camera's view from
// `from` to `to` in front of it, reaching back toward the sun by `reach_back` more, so casters
// behind the camera still shadow what it sees. The box's size depends only on that part of the
// view, not on which way the camera turns, and it moves in whole texels of its map, so shadow edges
// hold still.
Mat4 fit_shadow_view(const View& camera, Vec3 light_direction, float from, float to,
                     float reach_back, std::uint32_t resolution) {
    const std::optional<Mat4> clip_to_world = core::inverse(camera.view_projection);
    if (!clip_to_world.has_value()) {
        return Mat4{};
    }
    std::array<Vec3, 8> corners{};
    std::size_t corner = 0;
    for (const float depth : {clip_depth(camera, from), clip_depth(camera, to)}) {
        for (const float y : {-1.0f, 1.0f}) {
            for (const float x : {-1.0f, 1.0f}) {
                const Vec4 point = *clip_to_world * Vec4{x, y, depth, 1.0f};
                corners[corner++] = Vec3{point.x, point.y, point.z} * (1.0f / point.w);
            }
        }
    }
    Vec3 center{};
    for (const Vec3& point : corners) {
        center = center + point * (1.0f / 8.0f);
    }
    float radius = 0.0f;
    for (const Vec3& point : corners) {
        radius = std::max(radius, core::length(point - center));
    }
    // Rounded up, so small changes in the view don't change the box's size.
    radius = std::ceil(radius * 16.0f) / 16.0f;

    const Vec3 direction = core::normalized(light_direction);
    const Vec3 up = std::abs(direction.y) > 0.99f ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 1.0f, 0.0f};
    const float back = radius + reach_back;
    const Mat4 view = core::look_at(center - direction * back, center, up);
    Mat4 projection = core::orthographic(-radius, radius, -radius, radius, 0.0f, back + radius);

    // Moves the box so the world's origin falls on a texel, by less than one texel.
    const Vec4 origin = projection * view * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    const float half = static_cast<float>(resolution) * 0.5f;
    const float x = origin.x * half;
    const float y = origin.y * half;
    projection.columns[3].x += (std::round(x) - x) / half;
    projection.columns[3].y += (std::round(y) - y) / half;
    return projection * view;
}

void set_component(Vec4& vector, std::uint32_t index, float value) {
    switch (index) {
    case 0:
        vector.x = value;
        break;
    case 1:
        vector.y = value;
        break;
    case 2:
        vector.z = value;
        break;
    default:
        vector.w = value;
        break;
    }
}

// The frame's fog as the shaders read it (ADR 0146): see FrameUniforms::view_or_fog.
std::array<Vec4, 4> fog_uniforms(const Fog& fog, const View& camera, bool sun) {
    const float falloff = std::max(fog.falloff, 0.0f);
    // How dense it is at the camera's height, which the shader follows from there. Kept in range
    // far above or below it.
    const float thinner = std::clamp(falloff * (camera.eye.y - fog.height), -60.0f, 60.0f);
    return {extend(fog.color, std::clamp(fog.most, 0.0f, 1.0f)),
            Vec4{std::max(fog.density, 0.0f) * std::exp(-thinner), std::max(fog.start, 0.0f),
                 falloff, 0.0f},
            extend(sun ? fog.sun_color : Vec3{}, 0.0f),
            // How far light shows in it, which only forward_hd's shaders read: filled in with the
            // boxes (ADR 0164).
            Vec4{camera.z_far, std::clamp(fog.sky, 0.0f, 1.0f), 0.0f, 0.0f}};
}

// Whether light, patches or places of its own show in the frame's fog, which takes boxes.
bool needs_fog_boxes(const Frame& frame) {
    return !frame.fog_patches.empty() || (frame.fog.has_value() && (frame.fog->scattering > 0.0f ||
                                                                    frame.fog->patchiness > 0.0f));
}

// How far patches of `size` have drifted at a time, started over where they come again, so that it
// stays exact, and 1 over their size.
Vec4 fog_drift(Vec3 drift, float size, float time) {
    const float wide = std::max(size, 0.01f);
    const float repeats = wide * k_fog_repeats;
    return Vec4{std::fmod(drift.x * time, repeats), std::fmod(drift.y * time, repeats),
                std::fmod(drift.z * time, repeats), 1.0f / wide};
}

// The places with fog of their own, the nearest when there are too many. Returns how many.
std::size_t place_fog_patches(const Frame& frame,
                              std::array<FogUniforms::Patch, k_max_fog_patches>& out) {
    std::vector<std::pair<float, const FogPatch*>> nearest;
    for (const FogPatch& patch : frame.fog_patches) {
        const Vec4& middle = patch.box.columns[3];
        nearest.emplace_back(core::length(Vec3{middle.x, middle.y, middle.z} - frame.view->eye),
                             &patch);
    }
    if (nearest.size() > k_max_fog_patches) {
        std::ranges::stable_sort(nearest, {}, &std::pair<float, const FogPatch*>::first);
    }
    std::size_t count = 0;
    for (const auto& [distance, patch] : nearest) {
        if (count == k_max_fog_patches) {
            break;
        }
        // One that is flat has no inside.
        const std::optional<Mat4> to_box = core::inverse(patch->box);
        if (!to_box.has_value()) {
            continue;
        }
        FogUniforms::Patch& placed = out[count++];
        const std::array<Vec4, 4>& columns = to_box->columns;
        placed.to_box = {Vec4{columns[0].x, columns[1].x, columns[2].x, columns[3].x},
                         Vec4{columns[0].y, columns[1].y, columns[2].y, columns[3].y},
                         Vec4{columns[0].z, columns[1].z, columns[2].z, columns[3].z}};
        const Vec3 around = frame.fog->color;
        placed.color = extend(
            Vec3{patch->color.x * around.x, patch->color.y * around.y, patch->color.z * around.z} +
                patch->glow,
            std::max(patch->density, 0.0f));
        placed.shape = Vec4{std::clamp(patch->edge, 0.0f, 1.0f), patch->round ? 1.0f : 0.0f,
                            std::clamp(patch->patchiness, 0.0f, 1.0f), 0.0f};
        placed.drift = fog_drift(patch->drift, patch->patch_size, frame.material_time);
    }
    return count;
}

// The time and the wind as material shaders read them (ADR 0147): MaterialBlock::clock.
Vec4 material_clock(const Frame& frame) {
    Vec4 clock{frame.material_time, 0.0f, 0.0f, 0.0f};
    if (!frame.wind.has_value()) {
        return clock;
    }
    const Wind& wind = *frame.wind;
    const float length = std::hypot(wind.direction.x, wind.direction.z);
    // One that blows straight up or down, or nowhere, is none.
    if (length > 1e-6f && wind.strength > 0.0f) {
        clock.y = wind.direction.x / length * wind.strength;
        clock.z = wind.direction.z / length * wind.strength;
        clock.w = std::clamp(wind.gusts, 0.0f, 1.0f);
    }
    return clock;
}

// The color behind a scene without a sky, as sky.slang has the fog cover the horizon.
rhi::ClearColor fogged_background(rhi::ClearColor clear, const std::array<Vec4, 4>& fog) {
    const float path = std::max(fog[3].x - fog[1].y, 0.0f);
    const float amount = (1.0f - std::exp(-path * fog[1].x)) * fog[0].w;
    clear.r += (fog[0].x - clear.r) * amount;
    clear.g += (fog[0].y - clear.g) * amount;
    clear.b += (fog[0].z - clear.b) * amount;
    return clear;
}

// Splits the shadowed part of the view among the cascades, near ones short and far ones long, as a
// blend of even and logarithmic steps, and fits each one's box into its cell of the atlas.
// `bounds` gets what each cascade's box sees, for skipping casters outside it.
void fit_cascades(FrameUniforms& frame, const View& camera, Vec3 light_direction,
                  const Settings& settings, std::array<core::Frustum, k_max_cascades>& bounds) {
    const std::uint32_t count = settings.shadow_cascades;
    const std::uint32_t resolution = settings.shadow_resolution;
    const float near = camera.z_near;
    const float reach = std::clamp(settings.shadow_distance, near * 2.0f, camera.z_far);
    constexpr float k_logarithmic = 0.7f;

    const ShadowAtlas atlas = shadow_atlas(settings);
    float from = near;
    for (std::uint32_t cascade = 0; cascade < count; ++cascade) {
        const float step = static_cast<float>(cascade + 1) / static_cast<float>(count);
        const float even = near + (reach - near) * step;
        const float logarithmic = near * std::pow(reach / near, step);
        const float to = cascade + 1 == count ? reach
                                              : k_logarithmic * logarithmic +
                                                    (1.0f - k_logarithmic) * even;

        const Mat4 view = fit_shadow_view(camera, light_direction, from, to, reach, resolution);
        bounds[cascade] = core::frustum_from(view);
        // The world's size of one texel sets how far a surface moves along its normal.
        const Vec4 x_axis = view.columns[0];
        const float world_texel =
            2.0f / (static_cast<float>(resolution) *
                    std::max(core::length(Vec3{x_axis.x, x_axis.y, x_axis.z}), 1e-6f));

        frame.cascades[cascade] = atlas.into(atlas.cascade(cascade), view);
        set_component(frame.cascade_far, cascade, to);
        set_component(frame.cascade_normal_offset, cascade, world_texel * 1.5f);
        from = to;
    }
    frame.shadow_settings.x = static_cast<float>(count);

    // The camera's forward direction: through the middle of the near plane.
    if (const std::optional<Mat4> clip_to_world = core::inverse(camera.view_projection)) {
        const Vec4 middle = *clip_to_world * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
        const Vec3 point = Vec3{middle.x, middle.y, middle.z} * (1.0f / middle.w);
        frame.camera_forward =
            extend(core::normalized(point - camera.eye), settings.shadow_blend);
    }
}

// What a light sees for one view of its shadow: a square perspective from it along `direction`,
// `field` radians across, out to its range, and how far a point moves along its normal, for each
// meter from the light, to keep lit surfaces from shadowing themselves: one and a half texels of
// its square at that distance (ADR 0059).
struct LightView {
    Mat4 view_projection;
    float normal_offset = 0.0f;
    // The projection's focal length, one over the tangent of half its field, which forward.slang
    // works the view out with (ADR 0076).
    float focal = 1.0f;
};

LightView light_view(const Light& light, Vec3 direction, float field, std::uint32_t resolution) {
    const Vec3 up = std::abs(direction.y) > 0.99f ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 1.0f, 0.0f};
    const float far = std::max(light.range, 0.2f);
    const float near = std::clamp(far * 0.005f, 0.02f, 0.1f);
    const Mat4 view = core::look_at(light.position, light.position + direction, up);
    const Mat4 projection = core::perspective(field, 1.0f, near, far);
    const float texel_per_meter =
        2.0f * std::tan(field * 0.5f) / static_cast<float>(std::max(resolution, 1u));
    return LightView{projection * view, texel_per_meter * 1.5f, 1.0f / std::tan(field * 0.5f)};
}

// A spot's one view, down its cone: a little wider than it, so the filtered samples at its edge
// stay inside, but never so wide that the projection breaks down.
LightView spot_view(const Light& light, std::uint32_t resolution) {
    constexpr float k_widest = 2.9f;
    const float field = std::min(2.0f * std::max(light.outer_angle, light.inner_angle) + 0.05f,
                                 k_widest);
    const Vec3 direction = core::length(light.direction) > 0.0f ? core::normalized(light.direction)
                                                               : Vec3{0.0f, 0.0f, -1.0f};
    return light_view(light, direction, field, resolution);
}

// The ways a point light's six views look, in the order the shader picks them by: +X, -X, +Y, -Y,
// +Z, -Z (ADR 0060).
constexpr std::array<Vec3, k_point_faces> k_point_face_directions{
    Vec3{1.0f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
    Vec3{0.0f, -1.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{0.0f, 0.0f, -1.0f}};

// One of a point light's views. Each sees a little more than its quarter of the way around, a
// fraction past 90 degrees, so the filtered samples near where two meet stay inside the one the
// shader picks.
LightView point_face_view(const Light& light, std::uint32_t face, std::uint32_t resolution) {
    const float margin = 1.0f + 4.0f / static_cast<float>(std::max(resolution, 1u));
    return light_view(light, k_point_face_directions[face], 2.0f * std::atan(margin), resolution);
}

// What a light's shadow depends on, besides what it casts onto: its kind, place, direction, reach
// and cone. Two frames' lights with the same key draw the same views (ADR 0061).
struct LightKey {
    std::array<float, 10> values{};

    friend bool operator==(const LightKey&, const LightKey&) = default;
};

LightKey light_key(const Light& light) {
    return LightKey{{light.type == LightType::Spot ? 1.0f : 0.0f, light.position.x,
                     light.position.y, light.position.z, light.direction.x, light.direction.y,
                     light.direction.z, light.range, light.inner_angle, light.outer_angle}};
}

// A pipeline for parts drawn one side only, and one for double-sided parts.
struct SidedPipelines {
    OwnedPipeline one_sided;
    OwnedPipeline double_sided;
};

// The pipelines that draw lit parts.
struct LitPipelines {
    SidedPipelines forward;
    // Cut-out materials, with forward_masked.slang's discard.
    SidedPipelines masked;
    // Blended materials: premultiplied alpha, testing depth without writing it.
    SidedPipelines blended;
    // The same three, for skinned parts.
    SidedPipelines forward_skinned;
    SidedPipelines masked_skinned;
    SidedPipelines blended_skinned;
    // The first two in clusters, made only where the device draws those (ADR 0194).
    SidedPipelines forward_clusters;
    SidedPipelines masked_clusters;
};

// One part drawn in clusters, as clusters.slang reads it.
struct ClusterDraw {
    InstanceData instance;
    std::array<Vec4, 5> planes;
    Vec4 eye;
    std::array<std::uint32_t, 4> counts{};
};
static_assert(sizeof(InstanceData) == 10 * sizeof(Vec4));
constexpr std::uint32_t k_clusters_per_task = 32;
// Each one takes a part of the frame's memory for uniforms, so those past this many in a frame are
// drawn as without clusters.
constexpr std::size_t k_max_cluster_draws = 2048;

// The one for a part of a lit pass.
rhi::PipelineHandle lit_pipeline(const LitPipelines& lit, const MeshDraw& mesh,
                                 bool clusters = false) {
    const bool skinned = !mesh.joint_matrices.empty();
    const SidedPipelines* sided = nullptr;
    switch (mesh.material.alpha_mode) {
    case AlphaMode::Opaque:
        sided = clusters ? &lit.forward_clusters : skinned ? &lit.forward_skinned : &lit.forward;
        break;
    case AlphaMode::Mask:
        sided = clusters ? &lit.masked_clusters : skinned ? &lit.masked_skinned : &lit.masked;
        break;
    case AlphaMode::Blend:
        sided = skinned ? &lit.blended_skinned : &lit.blended;
        break;
    }
    return (mesh.material.double_sided ? sided->double_sided : sided->one_sided).get();
}

// A pipeline that draws into the window, and how to make its twin, which draws into the color
// filter's target instead (ADR 0103). The twin is made the first time a frame has a filter, so
// games that use none make no more pipelines.
struct WindowPipeline {
    rhi::PipelineHandle window;
    rhi::PipelineDesc desc;
    std::vector<rhi::VertexAttribute> attributes;
    std::vector<rhi::VertexAttribute> instance_attributes;
    OwnedPipeline filtered;
};

// The shaders that draw the scene in fog (ADR 0146), whose code slows every pixel on phones, so
// scenes without any draw without it. Skinned parts share theirs with static ones.
enum class FogShader : std::uint8_t {
    Lit,
    MaskedLit,
    LitLightShadows,
    MaskedLitLightShadows,
    Sky,
    ParticlesVertex,
    Particles,
    TrailsVertex,
    Trails,
    GpuTrailsVertex,
    GpuTrails,
    Count,
};
constexpr std::size_t k_fog_shaders = static_cast<std::size_t>(FogShader::Count);
constexpr std::array<std::string_view, k_fog_shaders> k_fog_shader_files{
    "forward_fog.frag",
    "forward_masked_fog.frag",
    "forward_fog_light_shadows.frag",
    "forward_masked_fog_light_shadows.frag",
    "sky_fog.frag",
    "particles_fog.vert",
    "particles_fog.frag",
    "trails_fog.vert",
    "trails_fog.frag",
    "trails_gpu_fog.vert",
    "trails_gpu_fog.frag",
};

// The first of them, which lit parts are drawn with.
constexpr std::size_t k_lit_fog_shaders = 4;

// A pipeline of the scene and how to make its twin for frames with fog, which is made the first
// time such a frame draws with it: each takes a slow phone over a tenth of a second.
struct FogTwin {
    rhi::PipelineHandle plain;
    rhi::PipelineDesc desc;
    std::vector<rhi::VertexAttribute> attributes;
    std::vector<rhi::VertexAttribute> instance_attributes;
    // Without a vertex shader of its own, the plain one's.
    std::optional<FogShader> vertex;
    FogShader fragment = FogShader::Lit;
    OwnedPipeline twin;
    bool failed = false;
};

// Every shader and pipeline, made from the compiled shader files together, and replaced together.
struct Pipelines {
    std::vector<OwnedShader> shaders;
    // Lit parts without spot and point lights' shadows, and, only where lights may cast shadows,
    // with them: the shaders that read them are slower on a Mali GPU for every pixel, so frames
    // with no light's shadow in view draw without (ADR 0063).
    LitPipelines lit;
    std::optional<LitPipelines> lit_light_shadows;
    OwnedPipeline lines;
    // Particles: premultiplied alpha, testing depth without writing it (ADR 0038).
    OwnedPipeline particles;
    // Trails: as particles, from vertices made each frame (ADR 0057).
    OwnedPipeline trails;
    // Trails of particles moved on the GPU (ADR 0066), built in the vertex shader. Only where the
    // device runs compute shaders.
    OwnedPipeline trails_gpu;
    // Soft particles (ADR 0058): in a pass of their own, without depth, reading the scene's.
    OwnedPipeline particles_soft;
    // Sprites: straight alpha, into the window without depth (ADR 0039).
    OwnedPipeline sprites;
    OwnedPipeline ui;
    OwnedPipeline ui_premultiplied;
    OwnedPipeline shadow;        // Only with shadows.
    OwnedPipeline shadow_masked; // Only with shadows.
    OwnedPipeline shadow_skinned;        // Only with shadows.
    OwnedPipeline shadow_masked_skinned; // Only with shadows.
    // Clears a square of the shadow map to the far plane (ADR 0061). Only with shadows.
    OwnedPipeline shadow_clear;
    OwnedPipeline tone_map;      // Only with HDR.
    // The same into the picture for an upscaler, when there is one.
    OwnedPipeline tone_map_picture;
    // And into the frame that pictures between frames are made from, when they are (ADR 0204).
    OwnedPipeline tone_map_frame;
    // The environment behind the scene (ADR 0040).
    OwnedPipeline sky;
    // Bloom's halving and adding back, only with HDR (ADR 0040).
    OwnedPipeline bloom_down;
    OwnedPipeline bloom_up;
    // forward_hd's (ADR 0163): the first pass over the scene, in LitPipelines' places for opaque
    // and cut-out parts, then ambient occlusion and temporal anti-aliasing.
    LitPipelines prepass;
    OwnedPipeline occlusion;
    OwnedPipeline occlusion_blur;
    // Shadows by rays, and the same without their noise (ADR 0201). Only with a ray scene.
    OwnedPipeline shadow_rays;
    OwnedPipeline shadow_blur;
    // Reflections and light by rays (ADR 0202): characters moved for rays to hit; surfaces'
    // materials; the light found, added up over frames and smoothed; the same for what is mirrored;
    // and both in one image.
    OwnedPipeline move_vertices;
    OwnedPipeline ray_surface;
    OwnedPipeline bounce_light;
    OwnedPipeline bounce_light_sum;
    OwnedPipeline bounce_light_smooth;
    OwnedPipeline mirror;
    OwnedPipeline mirror_sum;
    OwnedPipeline bounces;
    OwnedPipeline temporal;
    OwnedPipeline last_scene;
    // The fog's boxes lit, then added up (ADR 0164), decals' color and surface, and a picture
    // copied for lights to shine through (ADR 0165).
    OwnedPipeline fog_light;
    OwnedPipeline fog_sum;
    OwnedPipeline decal_color;
    OwnedPipeline decal_surface;
    OwnedPipeline light_pattern;
    // Choosing crowds' copies (ADR 0191). Only where the device can.
    OwnedPipeline crowd_draws;
    OwnedPipeline crowd;
    // The scene copied, for water to be drawn over it (ADR 0193).
    OwnedPipeline scene_copy;
    OwnedPipeline water;
    OwnedPipeline water_fog;
    // The frame onto the window through a color matrix (ADR 0103).
    OwnedPipeline color_filter;
    std::vector<WindowPipeline> window;
    // The fog's shaders, each made when a twin first needs it, and the twins.
    std::array<std::vector<std::byte>, k_fog_shaders> fog_code;
    std::array<std::vector<std::byte>, k_lit_fog_shaders> newer_fog_code;
    std::array<OwnedShader, k_fog_shaders> fog_shaders;
    std::array<OwnedShader, k_lit_fog_shaders> newer_fog_shaders;
    std::vector<FogTwin> fog;
};

// The stages a game's material shader is compiled into (ADR 0143), as the module's CMakeLists.txt
// lists them.
enum class MaterialStage : std::uint8_t {
    Vertex,
    SkinnedVertex,
    ShadowVertex,
    SkinnedShadowVertex,
    Fragment,
    MaskedFragment,
    LightShadowsFragment,
    MaskedLightShadowsFragment,
    FogFragment,
    MaskedFogFragment,
    FogLightShadowsFragment,
    MaskedFogLightShadowsFragment,
    MaskedShadowFragment,
    // Only 'forward_hd' has the rest (ADR 0163).
    PrepassVertex,
    SkinnedPrepassVertex,
    MaskedPrepassVertex,
    MaskedSkinnedPrepassVertex,
    PrepassFragment,
    MaskedPrepassFragment,
    Count,
};
constexpr std::size_t k_material_stages =
    static_cast<std::size_t>(k_hd ? MaterialStage::Count : MaterialStage::PrepassVertex);
constexpr std::array<std::string_view, static_cast<std::size_t>(MaterialStage::Count)>
    k_material_stage_files{
        "forward.vert",
        "forward_skinned.vert",
        "material_shadow.vert",
        "material_shadow_skinned.vert",
        "forward.frag",
        "forward_masked.frag",
        "forward_light_shadows.frag",
        "forward_masked_light_shadows.frag",
        "forward_fog.frag",
        "forward_masked_fog.frag",
        "forward_fog_light_shadows.frag",
        "forward_masked_fog_light_shadows.frag",
        "material_shadow.frag",
        "hd_prepass.vert",
        "hd_prepass_skinned.vert",
        "hd_prepass_masked.vert",
        "hd_prepass_masked_skinned.vert",
        "hd_prepass.frag",
        "hd_prepass_masked.frag",
    };
constexpr bool is_vertex(MaterialStage stage) {
    return stage <= MaterialStage::SkinnedShadowVertex ||
           (stage >= MaterialStage::PrepassVertex &&
            stage <= MaterialStage::MaskedSkinnedPrepassVertex);
}
// The file a stage is compiled to, less the graphics API's suffix.
std::string material_stage_file(std::size_t stage) {
    const std::string_view file = k_material_stage_files[stage];
    return std::format("{}{}", file.starts_with("forward") ? k_lit_shaders : "", file);
}

// One way of drawing a material shader, each with a pipeline of its own.
struct MaterialVariant {
    // Into the shadow map, where sides and blending don't matter.
    bool shadow = false;
    AlphaMode alpha_mode = AlphaMode::Opaque;
    bool skinned = false;
    bool double_sided = false;
    // Reading spot and point lights' shadows (ADR 0063).
    bool light_shadows = false;
    // In the scene's fog (ADR 0146).
    bool fog = false;
    // Into forward_hd's first pass (ADR 0163).
    bool prepass = false;

    static constexpr std::size_t k_count = k_hd ? 144 : 96;
    [[nodiscard]] constexpr std::size_t index() const {
        std::size_t at =
            (shadow ? 1u : (prepass ? 2u : 0u)) * 3 + static_cast<std::size_t>(alpha_mode);
        for (const bool way : {skinned, double_sided, light_shadows, fog}) {
            at = at * 2 + (way ? 1u : 0u);
        }
        return at;
    }
};

// A game's material shader. Its shaders and pipelines are made as something is drawn, or about to
// be, that needs them, as most materials need three of the 52 there could be.
struct MaterialShader {
    std::string name;
    MaterialShaderInfo info;
    std::array<std::vector<std::byte>, k_material_stages> code;
    std::array<OwnedShader, k_material_stages> shaders;
    struct Made {
        MaterialVariant variant;
        OwnedPipeline pipeline;
        // For frames with a color filter, when the pipeline draws into the window.
        OwnedPipeline filtered;
        bool failed = false;
    };
    std::array<Made, MaterialVariant::k_count> pipelines;
};

// The most that a frame's material shaders' parameters take, which each backend has room for beside
// the rest of a frame's uniforms. Each draw's start where a uniform block can, at worst every 256
// bytes, so this is 8192 draws with parameters of up to 60 floats.
constexpr std::size_t k_material_bytes_per_frame = 2 * 1024 * 1024;
constexpr std::size_t k_material_block_alignment = 256;

class ForwardRenderer final : public SceneRenderer {
public:
    explicit ForwardRenderer(core::Config config) : m_config(std::move(config)) {}

    ForwardRenderer(const ForwardRenderer&) = delete;
    ForwardRenderer& operator=(const ForwardRenderer&) = delete;

    ~ForwardRenderer() override {
        // Before the device's own objects, in no particular order: the device outlives this.
        m_pipelines.reset();
        m_material_shaders.clear();
        m_shadow_map.reset();
        m_light_texture.reset();
        m_flat_normal.reset();
        m_quad_corners.reset();
        m_quad_indices.reset();
        m_trail_ribbon.reset();
        m_trail_ribbon_indices.reset();
        m_hdr_color.reset();
        m_hdr_depth.reset();
        m_bloom.clear();
        m_filter_color.reset();
        m_filter_depth.reset();
        m_motion.reset();
        m_half_occlusion.reset();
        m_occlusion.reset();
        m_ray_noise.reset();
        m_ray_light.reset();
        m_leftover_map.reset();
        m_moved.clear();
        reset_bounces();
        m_history = {};
        m_picture.reset();
        m_fog_light = {};
        m_fog_sum.reset();
        m_decal_color.reset();
        m_decal_surface.reset();
        m_patterns.reset();
        m_box_corners.reset();
        m_box_indices.reset();
        m_crowd_draw_buffer.reset();
        m_crowd_instances.reset();
        m_crowd_first_pass.reset();
    }

    core::Result<void> start(rhi::Device& device) override {
        m_device = &device;
        core::Result<Settings> settings = read_settings(m_config, device);
        if (!settings.has_value()) {
            return settings.error();
        }
        m_settings = settings.value();
        // Even where a lower quality has turned both off: the scene's pipelines are made for it.
        m_prepass_always = k_hd && (m_settings.ambient_occlusion || m_settings.temporal ||
                                    m_settings.screen_reflections);
        m_prepass = m_prepass_always || (k_hd && m_settings.decals);

        if constexpr (k_sprites_only) {
            // No 3D scene: the window is drawn into directly, without HDR, shadows or lights.
            m_settings.hdr_format.reset();
            m_settings.shadow_resolution = 0;
            m_settings.shadow_cascades = 0;
            m_settings.bloom = false;
            core::Result<void> made = make_quad(device);
            if (!made.has_value()) {
                return made;
            }
            m_project = m_settings;
            m_description = "Only 2D: sprites, debug lines and the interface, straight into the "
                            "window";
            return {};
        } else {
            return start_scene(device);
        }
    }

    core::Result<void> load_shaders(const FileReader& read_file) override {
        core::Result<Pipelines> made = make_pipelines(read_file);
        if (!made.has_value()) {
            return made.error();
        }
        // Between frames, as hot reloading calls this, so nothing still draws with the old ones.
        m_pipelines = std::make_unique<Pipelines>(std::move(made).value());
        m_filter_failed = false;
        m_add_up_failed = {};
        return {};
    }

    bool set_quality(const Quality& quality) override {
        if constexpr (k_sprites_only) {
            return false;
        } else {
            const ShadowAtlas before = shadow_atlas(m_settings);
            const auto wanted = [this] {
                return std::tuple{m_settings.bloom,       m_settings.ambient_occlusion,
                                  m_settings.temporal,    m_settings.screen_reflections,
                                  m_settings.ray_shadows, m_settings.ray_reflections,
                                  m_settings.ray_light};
            };
            const auto targets = wanted();
            m_settings = lowered(m_project, quality);
            m_device->use_frame_pairs(shows_pairs());
            const ShadowAtlas after = shadow_atlas(m_settings);
            if (before != after || (m_settings.shadow_resolution > 0 && !m_shadow_map.exists())) {
                make_shadow_map();
            }
            if (targets != wanted()) {
                // Made again by the next frame, with bloom's images and the rest or without.
                m_hdr_color.reset();
                m_hdr_depth.reset();
                m_bloom.clear();
                m_bloom_sizes.clear();
                m_hdr_size = {};
            }
            return true;
        }
    }

    // Only forward_hd's tone mapping writes the picture that an upscaler reads, and only it has
    // what one that adds up frames needs.
    bool set_upscaler([[maybe_unused]] upscaler::Upscaler& upscaler) override {
        if constexpr (k_hd) {
            m_upscaler = m_settings.hdr_format.has_value() ? &upscaler : nullptr;
        }
        return m_upscaler != nullptr;
    }

    // Only forward_hd has the first pass, which says how everything moved.
    bool
    set_frame_generator([[maybe_unused]] frame_generation::FrameGenerator& generator) override {
        if constexpr (k_hd) {
            if (m_project.hdr_format.has_value() &&
                m_device->supports_render_target(k_motion_format) &&
                (m_project.only_generated || m_device->supports_frame_pairs())) {
                m_generator = &generator;
                m_prepass = true;
                m_prepass_always = true;
                m_device->use_frame_pairs(shows_pairs());
            }
        }
        return m_generator != nullptr;
    }

    // Only forward_hd has the first pass over the scene that rays start from.
    bool set_ray_scene([[maybe_unused]] ray_scene::RayScene& scene) override {
        if constexpr (k_hd) {
            if ((m_project.ray_shadows && m_project.shadow_resolution > 0) ||
                m_project.ray_bounces()) {
                m_ray_scene = &scene;
                m_prepass = true;
                m_prepass_always = true;
            }
        }
        return m_ray_scene != nullptr;
    }

    Features features() const override {
        if constexpr (k_hd) {
            return Features{.ambient_occlusion = m_project.ambient_occlusion,
                            .temporal_anti_aliasing = m_project.temporal,
                            .volumetric_fog = m_project.volumetric_fog,
                            .screen_reflections = m_project.screen_reflections,
                            .upscaling = m_upscaler != nullptr,
                            .ray_traced_shadows = m_ray_scene != nullptr && m_project.ray_shadows &&
                                                  m_project.shadow_resolution > 0,
                            .ray_traced_reflections =
                                m_ray_scene != nullptr && m_project.ray_reflections,
                            .ray_traced_light = m_ray_scene != nullptr && m_project.ray_light,
                            .frame_generation = m_generator != nullptr};
        } else {
            return {};
        }
    }

    bool draws_material_shaders() const override {
        return !k_sprites_only;
    }

    core::Result<MaterialShaderInfo> load_material_shader(std::string_view name,
                                                          const FileReader& read_file) override;
    core::Result<void> prepare_material_shader(MaterialShaderId shader,
                                               const MaterialShaderUse& use) override;

    bool draws_baked_light() const override {
        return k_hd && m_light_texture.exists();
    }
    core::Result<BakedRoomId> load_baked_light(BakedRoom room) override;
    void unload_baked_light(BakedRoomId room) override {
        m_rooms.erase(room);
    }

    bool use_clusters() override {
        m_clusters = k_hd && m_project.mesh_shaders && m_device != nullptr &&
                     m_device->supports_mesh_draws();
        return m_clusters;
    }

    bool draws_water() const override {
        return m_pipelines != nullptr && m_pipelines->water.exists() && m_water_grid.exists();
    }

    bool draws_crowds() const override {
        return m_pipelines != nullptr && m_pipelines->crowd.exists();
    }

    std::string_view describe() const override {
        return m_description;
    }

    FrameStats render(rhi::CommandList& commands, const Frame& frame) override;

private:
    // Every particle and sprite is this one square, placed and sized per instance.
    core::Result<void> make_quad(rhi::Device& device) {
        const core::Result<rhi::BufferHandle> corners = device.create_buffer(
            rhi::BufferUsage::Vertex, std::as_bytes(std::span(k_quad_corners)));
        if (!corners.has_value()) {
            return corners.error();
        }
        m_quad_corners = OwnedBuffer(device, corners.value());
        const core::Result<rhi::BufferHandle> corner_indices = device.create_buffer(
            rhi::BufferUsage::Index, std::as_bytes(std::span(k_particle_indices)));
        if (!corner_indices.has_value()) {
            return corner_indices.error();
        }
        m_quad_indices = OwnedBuffer(device, corner_indices.value());
        const core::Result<rhi::BufferHandle> ribbon = device.create_buffer(
            rhi::BufferUsage::Vertex, std::as_bytes(std::span(k_trail_ribbon)));
        if (!ribbon.has_value()) {
            return ribbon.error();
        }
        m_trail_ribbon = OwnedBuffer(device, ribbon.value());
        const core::Result<rhi::BufferHandle> ribbon_indices = device.create_buffer(
            rhi::BufferUsage::Index, std::as_bytes(std::span(k_trail_ribbon_indices)));
        if (!ribbon_indices.has_value()) {
            return ribbon_indices.error();
        }
        m_trail_ribbon_indices = OwnedBuffer(device, ribbon_indices.value());
        return {};
    }

    // The 'sprites' renderer's whole frame: the 2D world, its lines and the interface, into the
    // window. A 3D scene in the frame is left out, and said so once.
    FrameStats render_flat(rhi::CommandList& commands, const Frame& frame);
    // The 3D renderers' frame: the scene, then the 2D world, lines and interface over it.
    FrameStats render_scene(rhi::CommandList& commands, const Frame& frame);

    // The 3D renderers' start: what the scene needs beyond the square every renderer draws with.
    core::Result<void> start_scene(rhi::Device& device) {
        constexpr std::array<std::uint8_t, 4> k_flat{128, 128, 255, 255};
        const core::Result<rhi::TextureHandle> flat = device.create_texture(
            rhi::TextureDesc{.width = 1, .height = 1, .format = rhi::TextureFormat::Rgba8Unorm},
            std::as_bytes(std::span(k_flat)));
        if (!flat.has_value()) {
            return flat.error();
        }
        m_flat_normal = OwnedTexture(device, flat.value());

        if (core::Result<void> made = make_quad(device); !made.has_value()) {
            return made;
        }

        if constexpr (k_hd) {
            const core::Result<rhi::BufferHandle> corners = device.create_buffer(
                rhi::BufferUsage::Vertex, std::as_bytes(std::span(k_box_corners)));
            if (!corners.has_value()) {
                return corners.error();
            }
            m_box_corners = OwnedBuffer(device, corners.value());
            const core::Result<rhi::BufferHandle> indices = device.create_buffer(
                rhi::BufferUsage::Index, std::as_bytes(std::span(k_box_indices)));
            if (!indices.has_value()) {
                return indices.error();
            }
            m_box_indices = OwnedBuffer(device, indices.value());
        }

        // The lights' texture, rewritten each frame, with the frame's joints below the lights.
        // Without it, only the sun lights the scene, and skinned parts aren't drawn.
        const std::uint32_t light_rows = light_texture_rows(m_settings.max_skinned_joints);
        const rhi::TextureDesc light_desc{.width = k_light_texture_width,
                                          .height = light_rows,
                                          .format = rhi::TextureFormat::Rgba32Float,
                                          .generate_mipmaps = false,
                                          .dynamic = true};
        m_light_data.assign(std::size_t{k_light_texture_width} * light_rows, Vec4{});
        if (device.supports_texture_format(rhi::TextureFormat::Rgba32Float)) {
            const core::Result<rhi::TextureHandle> lights =
                device.create_texture(light_desc, std::as_bytes(std::span(m_light_data)));
            if (lights.has_value()) {
                m_light_texture = OwnedTexture(device, lights.value());
            } else {
                DREAM_LOG_WARNING("No point or spot lights: {}", lights.error().message);
            }
        } else {
            DREAM_LOG_WARNING("No point or spot lights: the device has no float textures");
        }

        std::string description;
        if (m_settings.hdr_format.has_value()) {
            description = std::format("The scene is drawn in HDR, into {}, with {} tone mapping",
                                      format_name(*m_settings.hdr_format),
                                      m_settings.tone_mapping == ToneMapping::PbrNeutral
                                          ? "PBR Neutral"
                                          : "no");
        } else {
            description = "The scene is drawn straight to the window, without HDR";
        }
        // Spot and point lights' shadows need the lights' texture, which carries their views.
        if (!m_light_texture.exists()) {
            m_settings.spot_shadows = 0;
            m_settings.spot_shadow_resolution = 0;
            m_settings.point_shadows = 0;
            m_settings.point_shadow_resolution = 0;
        }
        if (m_settings.shadow_resolution > 0) {
            make_shadow_map();
        }
        // What pipelines are made for, and what set_quality lowers.
        m_project = m_settings;
        if (m_settings.shadow_resolution > 0) {
            description += std::format("; shadows: {0} cascades of {1}x{1}, reaching {2} from the "
                                       "camera",
                                       m_settings.shadow_cascades, m_settings.shadow_resolution,
                                       m_settings.shadow_distance);
            description += m_settings.sun_shadow_samples == 1
                               ? std::string(", read with one sample a pixel")
                               : std::format(", read with {} samples a pixel",
                                             m_settings.sun_shadow_samples);
            description += m_settings.spot_shadows > 0
                               ? std::format(", and up to {0} spot lights' of {1}x{1}",
                                             m_settings.spot_shadows,
                                             m_settings.spot_shadow_resolution)
                               : std::string(", and none from spot lights");
            description += m_settings.point_shadows > 0
                               ? std::format(", and up to {0} point lights' of six {1}x{1}",
                                             m_settings.point_shadows,
                                             m_settings.point_shadow_resolution)
                               : std::string(", and none from point lights");
            if (m_settings.spot_shadows > 0 || m_settings.point_shadows > 0) {
                description += m_settings.shadow_cache
                                   ? ", kept while nothing they see changes"
                                   : ", drawn every frame";
                description += m_settings.light_shadow_samples == 1
                                   ? std::string(", read with one sample a pixel")
                                   : std::format(", read with {} samples a pixel",
                                                 m_settings.light_shadow_samples);
            }
            if (!m_device->filters_depth_compares()) {
                description += ", all filtered by the shaders";
            }
        } else {
            description += "; shadows are off";
        }
        description += m_settings.culling ? "; parts out of view are skipped" : "; culling is off";
        description += m_settings.lod_error > 0.0f
                           ? std::format("; simpler versions of parts within {} pixels",
                                         m_settings.lod_error)
                           : std::string("; parts are always drawn in full");
        description += "; materials are metallic-roughness PBR with normal maps, lit by the "
                       "environment when the scene has one";
        description += m_settings.bloom ? std::format("; bloom above {} at {}",
                                                      m_settings.bloom_threshold,
                                                      m_settings.bloom_intensity)
                                        : std::string("; no bloom");
        if constexpr (k_hd) {
            description +=
                m_settings.ambient_occlusion
                    ? std::format("; ambient occlusion within {} m", m_settings.occlusion_radius)
                    : std::string("; no ambient occlusion");
            description += m_settings.temporal ? "; temporal anti-aliasing" : "; no anti-aliasing";
            description += m_settings.decals ? "; decals" : "; no decals";
            description += m_settings.volumetric_fog ? "; fog that lights shine into"
                                                     : "; fog without light in it";
        }
        description += m_settings.soft_particles > 0.0f
                           ? std::format("; particles fade over {} m before surfaces",
                                         m_settings.soft_particles)
                           : std::string("; particles have hard edges");
        if (m_light_texture.exists()) {
            description += std::format(
                "; up to {} point and spot lights{}", m_settings.max_lights,
                k_clusters[0] * k_clusters[1] * k_clusters[2] > 1
                    ? std::format(", in {}x{}x{} clusters", k_clusters[0], k_clusters[1],
                                  k_clusters[2])
                    : std::string());
        }
        m_description = std::move(description);
        return {};
    }

    // Makes the shadow map the settings ask for, or turns shadows off if the device can't.
    // Whether anything that rays don't hit casts a shadow.
    [[nodiscard]] bool has_leftovers(const Frame& frame) const {
        const auto casts = [](const MeshDraw& mesh) {
            return in_pass(mesh, Pass::Shadow) || in_pass(mesh, Pass::ShadowMasked);
        };
        for (std::size_t index = 0; index < frame.meshes.size(); ++index) {
            if (m_hit_by_rays[index] == 0 && casts(frame.meshes[index])) {
                return true;
            }
        }
        return !m_crowd_draws.empty() && std::ranges::any_of(frame.crowds, [&](const Crowd& crowd) {
            return casts(crowd.mesh);
        });
    }

    bool make_leftover_map() {
        if (!m_leftover_map.exists()) {
            const ShadowAtlas atlas = shadow_atlas(m_settings);
            m_leftover_map = make_target({atlas.width(), atlas.height()}, k_depth_format);
        }
        return m_leftover_map.exists();
    }

    void make_shadow_map() {
        m_shadow_map.reset();
        // Made again by the next frame that needs it.
        m_leftover_map.reset();
        if (m_settings.shadow_resolution == 0) {
            return;
        }
        // The cascades and the spot and point lights' squares in one map, since shaders read one
        // shadow texture.
        const ShadowAtlas atlas = shadow_atlas(m_settings);
        const core::Result<rhi::TextureHandle> shadow_map = m_device->create_texture(
            rhi::TextureDesc{.width = atlas.width(),
                             .height = atlas.height(),
                             .format = k_depth_format,
                             .render_target = true},
            {});
        if (!shadow_map.has_value()) {
            DREAM_LOG_WARNING("Could not make the shadow map, so there are no shadows: {}",
                              shadow_map.error().message);
            m_settings.shadow_resolution = 0;
            m_settings.shadow_cascades = 0;
            m_settings.spot_shadows = 0;
            m_settings.spot_shadow_resolution = 0;
            m_settings.point_shadows = 0;
            m_settings.point_shadow_resolution = 0;
            return;
        }
        m_shadow_map = OwnedTexture(*m_device, shadow_map.value());
        m_shadow_map_fresh = true;
        m_spot_slots = {};
        m_point_slots = {};
    }

    bool m_warned_3d = false;

    // `newer` is for the fragment shader of a pipeline with a mesh shader. Those that trace rays
    // or draw clusters only have that form, as their names say (ADR 0205).
    core::Result<OwnedShader> load_shader(const FileReader& read_file, std::string_view name,
                                          rhi::ShaderStage stage, bool newer = false) {
        for (const std::string_view kind : {"_rays.", "_rays_compute.", "_clusters."}) {
            newer = newer || name.find(kind) != std::string_view::npos;
        }
        const auto code = read_file(std::format("assets:/shaders/{}{}", name,
                                                newer ? m_device->newer_shader_file_suffix()
                                                      : m_device->shader_file_suffix()));
        if (!code.has_value()) {
            return core::Error{code.error().code,
                               std::format("{} (does the game list a renderer module, which "
                                           "compiles its shaders?)",
                                           code.error().message)};
        }
        const auto shader = m_device->create_shader(stage, code.value());
        if (!shader.has_value()) {
            return shader.error();
        }
        return OwnedShader(*m_device, shader.value());
    }

    // Makes a pipeline, remembering in `made` how to make its twin if it draws into the window.
    core::Result<OwnedPipeline> make_pipeline(const rhi::PipelineDesc& desc, Pipelines& made);
    core::Result<Pipelines> make_pipelines(const FileReader& read_file);
    // Whether the frame has fog, with the twins of the pipelines it draws with made (ADR 0146).
    bool prepare_fog(const Frame& frame);
    void make_fog_twin(rhi::PipelineHandle plain);
    core::Result<rhi::ShaderHandle> fog_shader(FogShader which, bool clusters = false);
    // The 3D scene's pipelines, added to those make_pipelines made, which every renderer of this
    // file draws with.
    core::Result<Pipelines> make_scene_pipelines(const FileReader& read_file, Pipelines made);
    // forward_hd's own, added to those (ADR 0163).
    core::Result<void> make_hd_pipelines(const FileReader& read_file, Pipelines& made);
    // The frame's camera for the scene: moved by a fraction of a pixel for temporal anti-aliasing.
    [[nodiscard]] View scene_view(const Frame& frame) const;
    // How far that camera is moved, in pixels of the scene, to the right and down.
    [[nodiscard]] core::Vec2 jitter(platform::SurfaceSize window) const;
    // Finds where each part was a frame ago, and writes last frame's joints below this one's.
    void prepare_motion(rhi::CommandList& commands, const Frame& frame);
    // The first pass over the scene, and ambient occlusion from it. `uniforms` is the scene's.
    void draw_prepass(rhi::CommandList& commands, const Frame& frame, FrameUniforms uniforms,
                      const core::Frustum* bounds);
    // Gives the ray scene what rays may hit, and says whether there is one this frame, by which
    // m_rays_in_frame and m_bounces_in_frame go (ADR 0201, 0202).
    void prepare_rays(rhi::CommandList& commands, const Frame& frame, FrameStats& stats);
    // Moves a skinned or reshaped part's vertices on the graphics card, and returns the buffer they
    // are in, or nothing (ADR 0202).
    rhi::BufferHandle move_vertices(rhi::CommandList& commands, const MeshDraw& mesh);
    // Writes the lamps that light what rays hit after the last scene's texels.
    void prepare_bounce_lamps(const Frame& frame);
    // How many frames of light may add up, after what the lights did since the last one.
    float light_frames(const Frame& frame);
    void reset_bounces() {
        m_ray_surface.reset();
        m_bounce_light = {};
        m_bounce_light_history = {};
        m_mirror.reset();
        m_mirror_history = {};
        m_bounces.reset();
        m_bounce_history_usable = false;
    }
    // Reflections and light between surfaces by rays, into m_bounces.
    void draw_bounces(rhi::CommandList& commands, const Frame& frame, const FrameUniforms& uniforms,
                      bool decals);
    // Draws over all of `target` with the scene's uniforms and the screen's.
    void draw_ray_pass(rhi::CommandList& commands, const FrameUniforms& uniforms,
                       rhi::PipelineHandle pipeline, rhi::TextureHandle target,
                       platform::SurfaceSize size, const std::function<void()>& bind_textures);
    // What rays found, as `uniforms`, the scene's, has its sun. `leftovers` says whether the map of
    // what rays don't hit has anything.
    void draw_ray_shadows(rhi::CommandList& commands, const FrameUniforms& uniforms, bool sun,
                          bool leftovers);
    // Draws over the whole of `target` with one of forward_hd's pipelines, which reads the scene's
    // depth and what `bind` binds.
    void draw_screen(rhi::CommandList& commands, rhi::PipelineHandle pipeline,
                     rhi::TextureHandle target, platform::SurfaceSize size,
                     const std::function<void()>& bind_textures);
    // Makes one of forward_hd's targets, or nothing, which is logged.
    [[nodiscard]] OwnedTexture make_target(platform::SurfaceSize size, rhi::TextureFormat format);
    // Makes the fog's boxes if they aren't yet, and says whether there are any.
    bool make_fog_boxes();
    // Lights the fog's boxes and adds them up, for the scene's passes to read (ADR 0164).
    // `uniforms` is the scene's.
    void draw_fog(rhi::CommandList& commands, const Frame& frame, FrameUniforms uniforms,
                  bool shadow_map);
    // The frame's decals that are in view, ready to draw, and whether there are any and their
    // targets (ADR 0165).
    bool prepare_decals(const Frame& frame);
    void draw_decals(rhi::CommandList& commands, const Mat4& view_projection);
    // The place of a picture that a light shines through in the texture of them all, or nothing
    // when it is full. draw_patterns copies there what wasn't yet (ADR 0165).
    [[nodiscard]] std::optional<std::uint32_t> pattern_place(rhi::TextureHandle picture);
    void draw_patterns(rhi::CommandList& commands);
    // Adds the scene drawn to the frames before, and returns the sum's image, which the rest of the
    // frame reads in the scene's place. The scene's own without temporal anti-aliasing.
    rhi::TextureHandle draw_temporal(rhi::CommandList& commands);
    // The same by an upscaler that adds up frames, at the window's size, or an invalid handle.
    rhi::TextureHandle add_up(rhi::CommandList& commands, const Frame& given, bool prepass);
    // Whether frames have a second picture, for the frame after the one made before it (ADR 0204).
    [[nodiscard]] bool shows_pairs() const {
        return m_generator != nullptr && m_settings.generates && !m_settings.only_generated;
    }
    // Makes the two pictures that the generator reads, as large as the window. False when this
    // frame has none made.
    bool prepare_generated(platform::SurfaceSize window, bool prepass);
    // The game's shader for a part, or null for the standard surface.
    [[nodiscard]] MaterialShader* material_shader(MaterialShaderId id) const {
        return id > 0 && id <= m_material_shaders.size() ? m_material_shaders[id - 1].get()
                                                         : nullptr;
    }
    // The pipeline that draws `shader` this way, made if it isn't yet.
    core::Result<rhi::PipelineHandle> make_material_pipeline(MaterialShader& shader,
                                                             const MaterialVariant& variant);
    // The same, with a failure logged once. An invalid handle then stands for the standard surface.
    rhi::PipelineHandle material_pipeline(MaterialShader& shader, const MaterialVariant& variant);
    // Whether a shadow pass draws the part with its own shader: when that moves it, or may change
    // the holes of a cut-out one. The rest cast the standard shadow, which is cheaper.
    [[nodiscard]] bool casts_material_shadow(const MeshDraw& mesh) const {
        return material_shader(mesh.shader) != nullptr &&
               (mesh.shader_moves || mesh.material.alpha_mode == AlphaMode::Mask);
    }
    void fit_hdr_targets(platform::SurfaceSize size);
    void make_hd_targets(platform::SurfaceSize size);
    [[nodiscard]] rhi::PipelineDesc material_desc(const MaterialShader& shader,
                                                  const MaterialVariant& variant) const;
    core::Result<void> make_filtered(const MaterialShader& shader, MaterialShader::Made& made);
    // Makes what a frame with a color filter needs, and says whether it can be drawn with it.
    bool prepare_filter(const Frame& frame);
    // Binds the pipeline, or its twin when the frame is drawn into the color filter's target.
    void bind(rhi::CommandList& commands, rhi::PipelineHandle pipeline);
    // Whether the scene goes through the upscaler this frame, with the picture for it made.
    bool prepare_picture(platform::SurfaceSize window);
    // The pass that ends on the window: straight into it, or, with a color filter, into a target
    // that end_window_pass then draws onto it.
    void begin_window_pass(rhi::CommandList& commands, rhi::ClearColor clear_color);
    void end_window_pass(rhi::CommandList& commands, const Frame& frame);
    // Works out what every part draws this frame: its box in the world, the version of it for its
    // size on screen, and its instance data.
    void prepare_meshes(const Frame& frame, bool boxes);
    // Fills the lights' texture for this frame's view, and says whether any light reaches it.
    bool prepare_lights(const Frame& frame, FrameStats& stats);
    // Sends rooms' light on to the graphics card, a part each frame.
    void upload_rooms(rhi::CommandList& commands);
    // Writes the rooms in view and the last frame's picture after the lights.
    void prepare_rooms(const Frame& frame, const core::Frustum& bounds, FrameStats& stats);
    void keep_scene(rhi::CommandList& commands, rhi::TextureHandle scene, const Mat4& seen);
    // Writes each skinned part's joints below the lights, once for parts sharing a pose, and
    // tells each part's instance where they start (ADR 0071).
    void prepare_joints(std::span<const MeshDraw> meshes);
    // A signature of the shadow casters `view_projection` sees, as the shadow pass would draw them:
    // equal signatures draw the same. None when one of them is skinned, as poses change each frame,
    // or moved by the game's shader.
    [[nodiscard]] std::optional<std::uint64_t> caster_signature(const Frame& frame,
                                                                const Mat4& view_projection) const;

    // Has the graphics card choose the copies of crowds that each view draws: the camera, which is
    // view 0, and with their shadows, the sun's cascades and then the lights' views (ADR 0191).
    void prepare_crowds(rhi::CommandList& commands, const Frame& frame,
                        std::span<const core::Frustum> cascades, bool every_light, bool first_pass,
                        FrameStats& stats);
    // Makes room for that many chosen copies.
    bool make_crowd_room(std::uint32_t instances, std::uint32_t first_pass);
    // Draws those of one view that belong in the pass.
    void draw_crowds(rhi::CommandList& commands, const Frame& frame, Pass pass, std::uint32_t view,
                     FrameStats& stats);

    // Sends a material shader's time and parameters for the draws that follow, or says there is no
    // room left for them this frame.
    bool send_material_block(rhi::CommandList& commands, const MaterialShader& shader,
                             std::span<const std::byte> parameters);
    // What is bound for the parts drawn before, so that it is bound once for all that share it.
    struct Bound {
        rhi::PipelineHandle pipeline;
        rhi::BufferHandle vertices;
        rhi::BufferHandle indices;
        rhi::BufferHandle clusters;
        MaterialShaderId shader = 0;
        const std::byte* parameters = nullptr;
    };
    // Binds what drawing the part in the pass needs, but for its instances. False when there is no
    // room for its shader's parameters.
    bool bind_part(rhi::CommandList& commands, const MeshDraw& mesh, Pass pass, Bound& bound,
                   bool clusters = false);
    // Whether the pass draws the part in clusters (ADR 0194): whole ones only, as they are of its
    // full version, and none that a game's shader draws, which may move them.
    [[nodiscard]] bool uses_clusters(const MeshDraw& mesh, bool simplified, Pass pass) const {
        return k_hd && mesh.clusters.count > 0 && !simplified && !is_shadow(pass) &&
               pass != Pass::Blend && mesh.joint_matrices.empty() && !uses_shader(mesh, pass) &&
               m_clusters;
    }
    // Draws one part in clusters, whose pipeline is bound. False when it has no size.
    bool draw_clusters(rhi::CommandList& commands, const MeshDraw& mesh,
                       const InstanceData& instance);
    // Whether the pass draws the part with the game's shader.
    [[nodiscard]] bool uses_shader(const MeshDraw& mesh, Pass pass) const {
        return is_shadow(pass) ? casts_material_shadow(mesh)
                               : material_shader(mesh.shader) != nullptr;
    }
    // Draws the parts, or the shadow casters among them, that `view` sees, when one is given,
    // with one instanced draw for the parts that share a range of indices and a texture. With
    // `leftovers`, only those that rays don't hit.
    void draw_meshes(rhi::CommandList& commands, std::span<const MeshDraw> meshes, Pass pass,
                     const core::Frustum* view, FrameStats& stats, bool leftovers = false);
    void draw_lines(rhi::CommandList& commands, std::span<const LineVertex> lines,
                    FrameStats& stats);
    // Draws the frame's sprites with the 2D camera, batch after batch, into the window.
    void draw_sprites(rhi::CommandList& commands, const Frame& frame, FrameStats& stats);
    // Draws the frame's particles over the scene: blended batches farthest first, each of their
    // particles farthest first, then additive ones.
    // With `soft`, into the pass after the scene's, fading them where they meet the scene's depth.
    void draw_particles(rhi::CommandList& commands, const Frame& frame, FrameStats& stats,
                        bool soft = false);
    // Draws the frame's trails, each a ribbon facing the camera, made here as triangles.
    void draw_trails(rhi::CommandList& commands, const Frame& frame, FrameStats& stats);
    void draw_ui(rhi::CommandList& commands, const Frame& frame, FrameStats& stats);
    // Draws the environment behind everything, into the pass begun. Says whether it drew.
    bool draw_sky(rhi::CommandList& commands, const Frame& frame,
                  std::span<const std::byte> uniforms);
    // Adds the glow of the HDR target's brightest light back into it, between its pass and tone
    // mapping.
    void draw_bloom(rhi::CommandList& commands, rhi::TextureHandle scene);

    core::Config m_config;
    rhi::Device* m_device = nullptr;
    upscaler::Upscaler* m_upscaler = nullptr;

    // Shadows by rays (ADR 0201): the scene, when there is one, and whether the frame has it; which
    // of its parts are in it; and the lamps that rays go to, with their views of the shadow map.
    ray_scene::RayScene* m_ray_scene = nullptr;
    bool m_rays_in_frame = false;
    // Whether the frame has reflections or light by rays (ADR 0202).
    bool m_bounces_in_frame = false;
    std::vector<ray_scene::Solid> m_solids;
    std::vector<std::uint32_t> m_solid_parts;
    std::vector<std::uint8_t> m_solids_included;
    std::vector<std::uint8_t> m_hit_by_rays;
    struct RayLamp {
        Vec4 position_range;
        Vec4 direction_outer;
        Vec4 square;
        float normal_offset = 0.0f;
        std::uint32_t first_view = 0;
        std::uint32_t views = 0;
    };
    std::vector<RayLamp> m_ray_lamps;
    // What rays found, and the same without its noise, with ambient occlusion; and the shadow map,
    // laid out as the other, of what rays don't hit.
    OwnedTexture m_ray_noise;
    OwnedTexture m_ray_light;
    OwnedTexture m_leftover_map;
    // Characters' vertices where they are this frame, for rays to hit, by the id of the part that
    // they were made for; and those of this frame, by what parts share.
    struct Moved {
        OwnedBuffer vertices;
        std::uint32_t count = 0;
        std::uint64_t last_frame = 0;
    };
    std::unordered_map<std::uint64_t, Moved> m_moved;
    struct MovedNow {
        rhi::BufferHandle from;
        const Mat4* pose = nullptr;
        rhi::BufferHandle to;
    };
    std::vector<MovedNow> m_moved_now;
    // Reflections and light between surfaces (ADR 0202): what the surfaces are like; the light,
    // half as large as the scene, and with the frames before; the same for what is mirrored; and
    // both, one above the other, for the lit shaders.
    OwnedTexture m_ray_surface;
    std::array<OwnedTexture, 2> m_bounce_light;
    std::array<OwnedTexture, 2> m_bounce_light_history;
    OwnedTexture m_mirror;
    std::array<OwnedTexture, 2> m_mirror_history;
    OwnedTexture m_bounces;
    std::size_t m_newest_bounce = 0;
    bool m_bounce_history_usable = false;
    std::vector<std::pair<float, std::uint32_t>> m_bounce_lamp_order;
    MoveUniforms m_move_uniforms;
    // The last frame's lights, each with where it is and its color; and the frames that may add up.
    std::vector<std::pair<Vec3, Vec3>> m_lights_before;
    std::vector<std::pair<Vec3, Vec3>> m_lights_now;
    float m_light_frames = k_most_light_frames;

    // The scene's finished picture for it, as large as the HDR target.
    OwnedTexture m_picture;
    platform::SurfaceSize m_picture_size;
    platform::SurfaceSize m_picture_failed;
    // Whether the upscaler adds up this frame's scene, in the place of temporal anti-aliasing, and
    // the window's size at which it couldn't (ADR 0203).
    bool m_adds_up = false;
    platform::SurfaceSize m_add_up_failed;
    // Makes the pictures between frames from the last two frames' own, which it is given in turn;
    // whether the last one's is there, and the window's size at which there was no memory for them
    // (ADR 0204).
    frame_generation::FrameGenerator* m_generator = nullptr;
    std::array<OwnedTexture, 2> m_frames;
    platform::SurfaceSize m_frames_size;
    platform::SurfaceSize m_frames_failed;
    std::size_t m_newest_frame = 0;
    bool m_last_frame_usable = false;
    // The settings drawn with, and the project's, which set_quality lowers them from. Pipelines are
    // made for the project's, so a change of quality makes none.
    Settings m_settings;
    Settings m_project;
    std::string m_description;
    std::unique_ptr<Pipelines> m_pipelines;
    // The game's material shaders, each at its id less one (ADR 0143).
    std::vector<std::unique_ptr<MaterialShader>> m_material_shaders;
    // The block being sent, and how much of the frame's room for them is used.
    std::vector<std::byte> m_material_block;
    std::size_t m_material_bytes_used = 0;
    bool m_warned_material_bytes = false;
    Vec4 m_material_clock;
    OwnedTexture m_shadow_map;
    // The point and spot lights of the frame, with their clusters (ADR 0037).
    OwnedTexture m_light_texture;
    std::vector<Vec4> m_light_data;
    std::uint32_t m_light_rows_used = 0;
    // For each part, the texel its joints start at, or a negative number for none; each pose's
    // start, by its matrices; and how many rows of joints the frame wrote.
    std::vector<float> m_joint_start;
    std::unordered_map<const Mat4*, std::uint32_t> m_pose_start;
    std::uint32_t m_joint_rows_used = 0;
    bool m_warned_joints = false;
    struct LightReach {
        std::uint32_t light = 0;
        std::array<std::uint32_t, 3> low{};
        std::array<std::uint32_t, 3> high{};
    };
    std::vector<LightReach> m_light_reach;
    std::vector<std::uint32_t> m_cluster_counts;
    std::vector<std::uint32_t> m_cluster_starts;
    std::vector<std::uint32_t> m_cluster_limits;
    std::vector<std::pair<float, std::uint32_t>> m_light_order;
    // The views of the spot and point lights whose shadows the frame draws: what each sees, the
    // same squeezed into its square of the shadow map, and the square (ADR 0059, 0060).
    struct ShadowView {
        Mat4 view_projection;
        Mat4 in_atlas;
        rhi::ScissorRect square;
        // Whether to draw it again this frame, or keep what its square holds (ADR 0061).
        bool redraw = true;
    };
    std::vector<ShadowView> m_shadow_views;
    // What each square of a light's shadow holds, kept from frame to frame: valid once drawn, with
    // the signature of the casters it saw (ADR 0061).
    struct CachedSquare {
        bool valid = false;
        std::uint64_t signature = 0;
    };
    // A slot of the map for one light's shadow, a spot's square or a point light's six, and the
    // light it last held.
    struct LightSlot {
        std::optional<LightKey> light;
        std::array<CachedSquare, k_point_faces> squares{};
    };
    std::array<LightSlot, k_max_spot_shadows> m_spot_slots{};
    std::array<LightSlot, k_max_point_shadows> m_point_slots{};
    // The lights given shadows this frame: their place among the frame's lights, what they are, and
    // their slot.
    struct ShadowLight {
        std::uint32_t order = 0;
        LightKey key;
        std::optional<std::uint32_t> slot;
    };
    std::vector<ShadowLight> m_shadow_lights;
    // Whether the shadow map holds nothing yet, so the next shadow pass clears it and draws all.
    bool m_shadow_map_fresh = true;
    // Whether the frame draws lit parts with the shaders that read lights' shadows: only when one
    // is in view (ADR 0063).
    bool m_light_shadows_in_frame = false;
    // Whether this frame has fog, and whether any had (ADR 0146).
    bool m_fog_in_frame = false;
    bool m_fog_used = false;
    // One texel pointing straight out of the surface, for parts without a normal map.
    OwnedTexture m_flat_normal;
    // The camera's place and directions, for the passes over the whole screen (ADR 0163).
    void place_screen(const View& plain, const Mat4& drawn, const Mat4& last);
    // The stretches of water in view, over the scene as drawn so far, in a pass of their own
    // (ADR 0193). `bind_scene` binds what lit surfaces read.
    [[nodiscard]] core::Result<void> make_water_grid();
    [[nodiscard]] bool prepare_water(const Frame& frame, const core::Frustum* bounds);
    template <typename BindScene> void draw_water(rhi::CommandList& commands, const Frame& frame,
                                                  BindScene&& bind_scene, FrameStats& stats);

    // The square every particle is drawn as, and what draw_particles reuses between frames.
    OwnedBuffer m_quad_corners;
    OwnedBuffer m_quad_indices;
    // Every trail of particles moved on the GPU is this ribbon, built per instance (ADR 0066).
    OwnedBuffer m_trail_ribbon;
    OwnedBuffer m_trail_ribbon_indices;
    std::vector<ParticleInstance> m_particle_instances;
    std::vector<TrailVertex> m_trail_vertices;
    std::vector<std::pair<float, std::uint32_t>> m_particle_order;
    std::vector<std::pair<float, std::uint32_t>> m_batch_order;
    std::vector<SpriteInstance> m_sprite_instances;
    OwnedTexture m_hdr_color;
    OwnedTexture m_hdr_depth;
    // Bloom's images, each half the size of the last, starting at half the HDR target's.
    std::vector<OwnedTexture> m_bloom;
    std::vector<platform::SurfaceSize> m_bloom_sizes;
    platform::SurfaceSize m_hdr_size;
    // The color filter's target (ADR 0103), kept only while frames have a filter. With depth where
    // the 3D scene is drawn straight into it, without HDR.
    OwnedTexture m_filter_color;
    OwnedTexture m_filter_depth;
    platform::SurfaceSize m_filter_size;
    bool m_filtering = false;
    bool m_filter_failed = false;
    // What prepare_meshes works out for each part this frame, reused between frames.
    struct Chosen {
        std::uint32_t first_index = 0;
        std::uint32_t index_count = 0;
        bool simplified = false;
    };
    std::vector<core::Aabb> m_world_bounds;
    std::vector<Chosen> m_chosen;
    std::vector<InstanceData> m_instances;
    // The parts one pass draws, in draw order, and the instance data of one draw.
    std::vector<std::uint32_t> m_order;
    std::vector<InstanceData> m_batch;
    // Each blended part's squared distance from the eye, for drawing the farthest first.
    std::vector<float> m_distances;
    Vec3 m_eye;
    // What the camera sees of the world.
    core::Frustum m_seen;
    // Whether parts are drawn in clusters (ADR 0194), and how many were in this frame.
    bool m_clusters = false;
    std::size_t m_cluster_draws = 0;
    bool m_warned_instances = false;
    bool m_warned_light_lists = false;

    // forward_hd's (ADR 0163). Whether the scene has a first pass, and its targets: motion and
    // normals; ambient occlusion at half size, then whole; and the frames added up, one of which
    // each frame writes while it reads the other.
    bool m_prepass = false;
    // Whether every frame draws it, or only those with decals.
    bool m_prepass_always = false;
    OwnedTexture m_motion;
    OwnedTexture m_half_occlusion;
    OwnedTexture m_occlusion;
    std::array<OwnedTexture, 2> m_history;
    std::size_t m_newest_history = 0;
    // Whether the newest history holds the frame before this one.
    bool m_history_usable = false;
    std::uint64_t m_frame_number = 0;
    // The camera of the frame before, without its jitter, and whether there was one.
    struct LastCamera {
        Mat4 view_projection;
        Vec3 eye;
        Vec3 forward;
    };
    std::optional<LastCamera> m_last_camera;
    ScreenUniforms m_screen{};
    // Each part a frame ago, by its id: its model matrix, and where its joints started.
    struct LastPart {
        Mat4 model;
        std::uint64_t frame = 0;
        std::optional<std::uint32_t> first_joint;
    };
    std::unordered_map<std::uint64_t, LastPart> m_last_parts;
    std::vector<Vec4> m_last_joints;
    // What the first pass reads for each part.
    std::vector<InstanceData> m_prepass_instances;

    // The finished picture of the frame before, with its distances, and how its camera saw it
    // (ADR 0188).
    OwnedTexture m_last_scene;
    std::optional<Mat4> m_last_scene_view;

    // The light of rooms (ADR 0187), each in rows of its own of one texture.
    struct Room {
        BakedRoom light;
        std::uint32_t first_row = 0;
        std::uint32_t rows = 0;
        // How many of them the graphics card has.
        std::uint32_t uploaded = 0;
    };
    std::unordered_map<BakedRoomId, Room> m_rooms;
    BakedRoomId m_last_room = 0;
    OwnedTexture m_room_light;
    std::vector<std::pair<float, std::uint32_t>> m_room_order;

    // Crowds (ADR 0191): the draws the graphics card fills in, the copies it chose, as the lit pass
    // and shadows read them and as the first pass does, and the frame's draws.
    // Water's grid, the scene without water, and the stretches in view this frame.
    OwnedBuffer m_water_grid;
    OwnedBuffer m_water_grid_indices;
    std::uint32_t m_water_grid_count = 0;
    OwnedTexture m_water_scene;
    std::vector<std::uint32_t> m_water_in_view;

    OwnedBuffer m_crowd_draw_buffer;
    OwnedBuffer m_crowd_instances;
    OwnedBuffer m_crowd_first_pass;
    std::uint32_t m_crowd_room = 0;
    std::uint32_t m_crowd_first_pass_room = 0;
    struct CrowdDraw {
        std::uint32_t crowd = 0;
        std::uint32_t view = 0;
        std::uint32_t first_instance = 0;
        std::uint32_t room = 0;
        std::uint32_t first_index = 0;
        std::uint32_t index_count = 0;
    };
    std::vector<CrowdDraw> m_crowd_draws;
    std::vector<CrowdUniforms> m_crowd_runs;
    bool m_crowds_failed = false;
    bool m_warned_crowds = false;

    // The fog's boxes (ADR 0164): the light in each, one of which each frame writes while it reads
    // the other, and those added up. Made for the first frame whose fog lights shine into.
    std::array<OwnedTexture, 2> m_fog_light;
    OwnedTexture m_fog_sum;
    std::size_t m_newest_fog = 0;
    bool m_fog_failed = false;
    // Whether this frame's fog has them, and what the last frame's saw, if it had them.
    bool m_fog_boxes_in_frame = false;
    struct LastFog {
        LastCamera camera;
        float reach = 0.0f;
        std::uint64_t frame = 0;
    };
    std::optional<LastFog> m_last_fog;

    // Decals (ADR 0165): what they leave on the screen, made for the first frame with some, and the
    // frame's, one draw for each run of them that shares its textures.
    OwnedTexture m_decal_color;
    OwnedTexture m_decal_surface;
    bool m_decals_failed = false;
    OwnedBuffer m_box_corners;
    OwnedBuffer m_box_indices;
    std::vector<DecalInstance> m_decal_instances;
    struct DecalRun {
        rhi::TextureHandle texture;
        rhi::TextureHandle normal_texture;
        std::size_t first = 0;
        std::size_t count = 0;
    };
    std::vector<DecalRun> m_decal_runs;
    bool m_warned_decals = false;

    // The pictures lights shine through (ADR 0165), copied into one texture as lights first use
    // them, and which are to be copied this frame.
    struct Pattern {
        rhi::TextureHandle picture;
        std::uint64_t last_used = 0;
        bool copied = false;
    };
    OwnedTexture m_patterns;
    std::array<Pattern, k_max_patterns> m_pattern_places{};
    bool m_patterns_fresh = true;
    bool m_patterns_failed = false;
    bool m_warned_patterns = false;
};

core::Result<OwnedPipeline> ForwardRenderer::make_pipeline(const rhi::PipelineDesc& desc,
                                                           Pipelines& made) {
    const core::Result<rhi::PipelineHandle> created = m_device->create_pipeline(desc);
    if (!created.has_value()) {
        return created.error();
    }
    if (!desc.color_target.has_value() && !desc.depth_target.has_value()) {
        // The attributes are copied, as the caller's may not outlive this call.
        made.window.push_back(WindowPipeline{
            .window = created.value(),
            .desc = desc,
            .attributes = {desc.attributes.begin(), desc.attributes.end()},
            .instance_attributes = {desc.instance_attributes.begin(),
                                    desc.instance_attributes.end()},
            .filtered = {}});
    }
    return OwnedPipeline(*m_device, created.value());
}

core::Result<Pipelines> ForwardRenderer::make_pipelines(const FileReader& read_file) {
    Pipelines made;
    const auto shader = [&](std::string_view name,
                            rhi::ShaderStage stage) -> core::Result<rhi::ShaderHandle> {
        core::Result<OwnedShader> loaded = load_shader(read_file, name, stage);
        if (!loaded.has_value()) {
            return loaded.error();
        }
        made.shaders.push_back(std::move(loaded).value());
        return made.shaders.back().get();
    };
    const auto pipeline = [&](const rhi::PipelineDesc& desc) {
        return make_pipeline(desc, made);
    };

    // What every renderer of this file draws: the 2D world's sprites, debug lines and the
    // interface. The 'sprites' renderer draws nothing else, so it makes only these.
    constexpr std::array k_corner_attributes{
        rhi::VertexAttribute{0, rhi::VertexFormat::Float2, 0},
    };
    const auto make_overlays = [&]() -> core::Result<void> {
        const core::Result<rhi::ShaderHandle> line_vertex =
            shader("debug_lines.vert", rhi::ShaderStage::Vertex);
        if (!line_vertex.has_value()) {
            return line_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> line_fragment =
            shader("debug_lines.frag", rhi::ShaderStage::Fragment);
        if (!line_fragment.has_value()) {
            return line_fragment.error();
        }
        constexpr std::array k_line_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float3, offsetof(LineVertex, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float4, offsetof(LineVertex, color)},
        };
        core::Result<OwnedPipeline> lines = pipeline(rhi::PipelineDesc{
            .vertex_shader = line_vertex.value(),
            .fragment_shader = line_fragment.value(),
            .vertex_stride = sizeof(LineVertex),
            .attributes = k_line_attributes,
            .topology = rhi::PrimitiveTopology::Lines,
            .depth_test = false,
            .cull = rhi::CullMode::None,
        });
        if (!lines.has_value()) {
            return lines.error();
        }
        made.lines = std::move(lines).value();

        const core::Result<rhi::ShaderHandle> sprite_vertex =
            shader("sprites.vert", rhi::ShaderStage::Vertex);
        if (!sprite_vertex.has_value()) {
            return sprite_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> sprite_fragment =
            shader("sprites.frag", rhi::ShaderStage::Fragment);
        if (!sprite_fragment.has_value()) {
            return sprite_fragment.error();
        }
        constexpr std::array k_sprite_attributes{
            rhi::VertexAttribute{1, rhi::VertexFormat::Float4, offsetof(SpriteInstance, position_size)},
            rhi::VertexAttribute{2, rhi::VertexFormat::Float4, offsetof(SpriteInstance, uv_rect)},
            rhi::VertexAttribute{3, rhi::VertexFormat::Float4, offsetof(SpriteInstance, color)},
            rhi::VertexAttribute{4, rhi::VertexFormat::Float4, offsetof(SpriteInstance, pivot_turn)},
        };
        core::Result<OwnedPipeline> sprites = pipeline(rhi::PipelineDesc{
            .vertex_shader = sprite_vertex.value(),
            .fragment_shader = sprite_fragment.value(),
            .vertex_stride = sizeof(core::Vec2),
            .attributes = k_corner_attributes,
            .instance_stride = sizeof(SpriteInstance),
            .instance_attributes = k_sprite_attributes,
            .blend = rhi::BlendMode::Alpha,
            .depth_test = false,
            .cull = rhi::CullMode::None,
        });
        if (!sprites.has_value()) {
            return sprites.error();
        }
        made.sprites = std::move(sprites).value();

        const core::Result<rhi::ShaderHandle> ui_vertex =
            shader("ui.vert", rhi::ShaderStage::Vertex);
        if (!ui_vertex.has_value()) {
            return ui_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> ui_fragment =
            shader("ui.frag", rhi::ShaderStage::Fragment);
        if (!ui_fragment.has_value()) {
            return ui_fragment.error();
        }
        constexpr std::array k_ui_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ui::Vertex, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(ui::Vertex, uv)},
            rhi::VertexAttribute{2, rhi::VertexFormat::UByte4Norm, offsetof(ui::Vertex, color)},
        };
        rhi::PipelineDesc ui_desc{
            .vertex_shader = ui_vertex.value(),
            .fragment_shader = ui_fragment.value(),
            .vertex_stride = sizeof(ui::Vertex),
            .attributes = k_ui_attributes,
            .blend = rhi::BlendMode::Alpha,
            .depth_test = false,
            .cull = rhi::CullMode::None,
        };
        core::Result<OwnedPipeline> ui = pipeline(ui_desc);
        if (!ui.has_value()) {
            return ui.error();
        }
        made.ui = std::move(ui).value();
        ui_desc.blend = rhi::BlendMode::PremultipliedAlpha;
        core::Result<OwnedPipeline> ui_premultiplied = pipeline(ui_desc);
        if (!ui_premultiplied.has_value()) {
            return ui_premultiplied.error();
        }
        made.ui_premultiplied = std::move(ui_premultiplied).value();

        const core::Result<rhi::ShaderHandle> filter_vertex =
            shader("color_filter.vert", rhi::ShaderStage::Vertex);
        if (!filter_vertex.has_value()) {
            return filter_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> filter_fragment =
            shader("color_filter.frag", rhi::ShaderStage::Fragment);
        if (!filter_fragment.has_value()) {
            return filter_fragment.error();
        }
        constexpr std::array k_screen_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ScreenVertex, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(ScreenVertex, uv)},
        };
        core::Result<OwnedPipeline> color_filter = pipeline(rhi::PipelineDesc{
            .vertex_shader = filter_vertex.value(),
            .fragment_shader = filter_fragment.value(),
            .vertex_stride = sizeof(ScreenVertex),
            .attributes = k_screen_attributes,
            .depth_test = false,
            .cull = rhi::CullMode::None,
        });
        if (!color_filter.has_value()) {
            return color_filter.error();
        }
        made.color_filter = std::move(color_filter).value();
        // It only ever draws into the window, so it needs no twin.
        made.window.pop_back();
        return {};
    };
    if (core::Result<void> overlays = make_overlays(); !overlays.has_value()) {
        return overlays.error();
    }
    if constexpr (k_sprites_only) {
        return made;
    } else {
        return make_scene_pipelines(read_file, std::move(made));
    }
}

core::Result<Pipelines> ForwardRenderer::make_scene_pipelines(const FileReader& read_file,
                                                              Pipelines made) {
    rhi::Device& device = *m_device;
    const std::optional<rhi::TextureFormat> hdr = m_project.hdr_format;
    const auto shader = [&](std::string_view name, rhi::ShaderStage stage,
                            bool newer = false) -> core::Result<rhi::ShaderHandle> {
        core::Result<OwnedShader> loaded = load_shader(read_file, name, stage, newer);
        if (!loaded.has_value()) {
            return loaded.error();
        }
        made.shaders.push_back(std::move(loaded).value());
        return made.shaders.back().get();
    };
    const auto pipeline = [&](const rhi::PipelineDesc& desc) {
        return make_pipeline(desc, made);
    };
    // The same, with a twin for frames with fog.
    const auto scene_pipeline = [&](const rhi::PipelineDesc& desc,
                                    std::optional<FogShader> fog_vertex, FogShader fog_fragment) {
        core::Result<OwnedPipeline> plain = make_pipeline(desc, made);
        if (plain.has_value()) {
            made.fog.push_back(
                FogTwin{.plain = plain.value().get(),
                        .desc = desc,
                        .attributes = {desc.attributes.begin(), desc.attributes.end()},
                        .instance_attributes = {desc.instance_attributes.begin(),
                                                desc.instance_attributes.end()},
                        .vertex = fog_vertex,
                        .fragment = fog_fragment,
                        .twin = {}});
        }
        return plain;
    };
    for (std::size_t index = 0; index < k_fog_shaders; ++index) {
        const std::string_view file = k_fog_shader_files[index];
        auto code = read_file(std::format("assets:/shaders/{}{}{}", k_lit_shaders, file,
                                          device.shader_file_suffix()));
        if (!code.has_value()) {
            return code.error();
        }
        made.fog_code[index] = std::move(code).value();
        // And for parts in clusters, where the device takes other files for those (ADR 0205).
        if (!m_clusters || index >= k_lit_fog_shaders ||
            device.newer_shader_file_suffix() == device.shader_file_suffix()) {
            continue;
        }
        auto newer = read_file(std::format("assets:/shaders/{}{}{}", k_lit_shaders, file,
                                           device.newer_shader_file_suffix()));
        if (!newer.has_value()) {
            return newer.error();
        }
        made.newer_fog_code[index] = std::move(newer).value();
    }
    constexpr std::array k_corner_attributes{
        rhi::VertexAttribute{0, rhi::VertexFormat::Float2, 0},
    };

    const core::Result<rhi::ShaderHandle> vertex =
        shader(std::format("{}forward.vert", k_lit_shaders), rhi::ShaderStage::Vertex);
    if (!vertex.has_value()) {
        return vertex.error();
    }
    const core::Result<rhi::ShaderHandle> skinned_vertex =
        shader(std::format("{}forward_skinned.vert", k_lit_shaders), rhi::ShaderStage::Vertex);
    if (!skinned_vertex.has_value()) {
        return skinned_vertex.error();
    }
    // The shaders that take the vertex shader's place for parts in clusters (ADR 0194).
    std::optional<std::pair<rhi::ShaderHandle, rhi::ShaderHandle>> clusters;
    if (m_clusters) {
        const core::Result<rhi::ShaderHandle> task =
            shader("hd_forward_clusters.task", rhi::ShaderStage::Task);
        if (!task.has_value()) {
            return task.error();
        }
        const core::Result<rhi::ShaderHandle> mesh =
            shader("hd_forward_clusters.mesh", rhi::ShaderStage::Mesh);
        if (!mesh.has_value()) {
            return mesh.error();
        }
        clusters.emplace(task.value(), mesh.value());
    }
    // One-sided and double-sided versions of a lit pipeline (ADR 0034), for static or skinned
    // parts.
    const auto sided = [&](rhi::ShaderHandle fragment_shader, FogShader fog, rhi::BlendMode blend,
                           bool skinned, SidedPipelines& out) -> core::Result<void> {
        rhi::PipelineDesc desc{
            .vertex_shader = skinned ? skinned_vertex.value() : vertex.value(),
            .fragment_shader = fragment_shader,
            .vertex_stride = sizeof(MeshVertex),
            .attributes = skinned ? std::span<const rhi::VertexAttribute>(k_skinned_attributes)
                                  : std::span<const rhi::VertexAttribute>(k_attributes),
            .instance_stride = sizeof(InstanceData),
            .instance_attributes = k_instance_attributes,
            .blend = blend,
            // Blended surfaces don't hide what is behind them, even each other.
            .depth_write = blend == rhi::BlendMode::Opaque,
            .depth_bias = k_lit_depth_bias,
            .color_target = hdr,
            .depth_target = hdr.has_value() ? std::optional(k_depth_format) : std::nullopt,
        };
        core::Result<OwnedPipeline> one_sided = scene_pipeline(desc, std::nullopt, fog);
        if (!one_sided.has_value()) {
            return one_sided.error();
        }
        desc.cull = rhi::CullMode::None;
        core::Result<OwnedPipeline> double_sided = scene_pipeline(desc, std::nullopt, fog);
        if (!double_sided.has_value()) {
            return double_sided.error();
        }
        out.one_sided = std::move(one_sided).value();
        out.double_sided = std::move(double_sided).value();
        return {};
    };
    // Every lit pipeline, from the forward fragment shaders whose files end in `suffix`.
    // Their twins' are `fog` and `masked_fog`.
    const auto lit = [&](std::string_view suffix, FogShader fog, FogShader masked_fog,
                         LitPipelines& out) -> core::Result<void> {
        std::array<rhi::ShaderHandle, 4> fragments{};
        const std::array<std::string_view, 4> names{"forward", "forward_masked", "forward_skinned",
                                                    "forward_masked_skinned"};
        for (std::size_t index = 0; index < names.size(); ++index) {
            const core::Result<rhi::ShaderHandle> fragment =
                shader(std::format("{}{}{}.frag", k_lit_shaders, names[index], suffix),
                       rhi::ShaderStage::Fragment);
            if (!fragment.has_value()) {
                return fragment.error();
            }
            fragments[index] = fragment.value();
        }
        struct LitKind {
            rhi::ShaderHandle fragment;
            FogShader fog;
            rhi::BlendMode blend;
            bool skinned;
            SidedPipelines* out;
        };
        if (clusters.has_value()) {
            for (const auto& [index, twin, kept] :
                 {std::tuple{std::size_t{0}, fog, &out.forward_clusters},
                  std::tuple{std::size_t{1}, masked_fog, &out.masked_clusters}}) {
                core::Result<rhi::ShaderHandle> fragment = fragments[index];
                if (device.newer_shader_file_suffix() != device.shader_file_suffix()) {
                    fragment =
                        shader(std::format("{}{}{}.frag", k_lit_shaders, names[index], suffix),
                               rhi::ShaderStage::Fragment, true);
                    if (!fragment.has_value()) {
                        return fragment.error();
                    }
                }
                rhi::PipelineDesc desc{
                    .fragment_shader = fragment.value(),
                    .task_shader = clusters->first,
                    .mesh_shader = clusters->second,
                    .depth_bias = k_lit_depth_bias,
                    .color_target = hdr,
                    .depth_target = hdr.has_value() ? std::optional(k_depth_format) : std::nullopt,
                };
                for (OwnedPipeline* const made_one : {&kept->one_sided, &kept->double_sided}) {
                    core::Result<OwnedPipeline> created = scene_pipeline(desc, std::nullopt, twin);
                    if (!created.has_value()) {
                        return created.error();
                    }
                    *made_one = std::move(created).value();
                    desc.cull = rhi::CullMode::None;
                }
            }
        }
        for (const LitKind& kind : {
                 LitKind{fragments[0], fog, rhi::BlendMode::Opaque, false, &out.forward},
                 LitKind{fragments[1], masked_fog, rhi::BlendMode::Opaque, false, &out.masked},
                 LitKind{fragments[0], fog, rhi::BlendMode::PremultipliedAlpha, false,
                         &out.blended},
                 LitKind{fragments[2], fog, rhi::BlendMode::Opaque, true, &out.forward_skinned},
                 LitKind{fragments[3], masked_fog, rhi::BlendMode::Opaque, true,
                         &out.masked_skinned},
                 LitKind{fragments[2], fog, rhi::BlendMode::PremultipliedAlpha, true,
                         &out.blended_skinned},
             }) {
            if (auto made_kind =
                    sided(kind.fragment, kind.fog, kind.blend, kind.skinned, *kind.out);
                !made_kind.has_value()) {
                return made_kind.error();
            }
        }
        return {};
    };
    if (core::Result<void> made_lit = lit("", FogShader::Lit, FogShader::MaskedLit, made.lit);
        !made_lit.has_value()) {
        return made_lit.error();
    }
    if (m_project.spot_shadows > 0 || m_project.point_shadows > 0) {
        made.lit_light_shadows.emplace();
        if (core::Result<void> made_lit =
                lit("_light_shadows", FogShader::LitLightShadows, FogShader::MaskedLitLightShadows,
                    *made.lit_light_shadows);
            !made_lit.has_value()) {
            return made_lit.error();
        }
    }

    const core::Result<rhi::ShaderHandle> particle_vertex =
        shader("particles.vert", rhi::ShaderStage::Vertex);
    if (!particle_vertex.has_value()) {
        return particle_vertex.error();
    }
    const core::Result<rhi::ShaderHandle> particle_fragment =
        shader("particles.frag", rhi::ShaderStage::Fragment);
    if (!particle_fragment.has_value()) {
        return particle_fragment.error();
    }
    constexpr std::array k_particle_attributes{
        rhi::VertexAttribute{1, rhi::VertexFormat::Float4, offsetof(ParticleInstance, position_size)},
        rhi::VertexAttribute{2, rhi::VertexFormat::Float4, offsetof(ParticleInstance, color)},
        rhi::VertexAttribute{3, rhi::VertexFormat::Float4, offsetof(ParticleInstance, turn)},
        rhi::VertexAttribute{4, rhi::VertexFormat::Float4, offsetof(ParticleInstance, uv_rect)},
    };
    core::Result<OwnedPipeline> particles = scene_pipeline(
        rhi::PipelineDesc{
            .vertex_shader = particle_vertex.value(),
            .fragment_shader = particle_fragment.value(),
            .vertex_stride = sizeof(core::Vec2),
            .attributes = k_corner_attributes,
            .instance_stride = sizeof(ParticleInstance),
            .instance_attributes = k_particle_attributes,
            .blend = rhi::BlendMode::PremultipliedAlpha,
            .depth_write = false,
            .cull = rhi::CullMode::None,
            .color_target = hdr,
            .depth_target = hdr.has_value() ? std::optional(k_depth_format) : std::nullopt,
        },
        FogShader::ParticlesVertex, FogShader::Particles);
    if (!particles.has_value()) {
        return particles.error();
    }
    made.particles = std::move(particles).value();
    // The same, for soft particles: they test the scene's depth themselves, reading it, so their
    // pass has none of its own.
    if (hdr.has_value()) {
        core::Result<OwnedPipeline> soft = scene_pipeline(
            rhi::PipelineDesc{
                .vertex_shader = particle_vertex.value(),
                .fragment_shader = particle_fragment.value(),
                .vertex_stride = sizeof(core::Vec2),
                .attributes = k_corner_attributes,
                .instance_stride = sizeof(ParticleInstance),
                .instance_attributes = k_particle_attributes,
                .blend = rhi::BlendMode::PremultipliedAlpha,
                .depth_test = false,
                .depth_write = false,
                .cull = rhi::CullMode::None,
                .color_target = hdr,
            },
            FogShader::ParticlesVertex, FogShader::Particles);
        if (!soft.has_value()) {
            return soft.error();
        }
        made.particles_soft = std::move(soft).value();
    }
    const core::Result<rhi::ShaderHandle> trail_vertex =
        shader("trails.vert", rhi::ShaderStage::Vertex);
    if (!trail_vertex.has_value()) {
        return trail_vertex.error();
    }
    const core::Result<rhi::ShaderHandle> trail_fragment =
        shader("trails.frag", rhi::ShaderStage::Fragment);
    if (!trail_fragment.has_value()) {
        return trail_fragment.error();
    }
    constexpr std::array k_trail_attributes{
        rhi::VertexAttribute{0, rhi::VertexFormat::Float3, offsetof(TrailVertex, position)},
        rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(TrailVertex, uv)},
        rhi::VertexAttribute{2, rhi::VertexFormat::Float4, offsetof(TrailVertex, color)},
    };
    core::Result<OwnedPipeline> trails = scene_pipeline(
        rhi::PipelineDesc{
            .vertex_shader = trail_vertex.value(),
            .fragment_shader = trail_fragment.value(),
            .vertex_stride = sizeof(TrailVertex),
            .attributes = k_trail_attributes,
            .blend = rhi::BlendMode::PremultipliedAlpha,
            .depth_write = false,
            .cull = rhi::CullMode::None,
            .color_target = hdr,
            .depth_target = hdr.has_value() ? std::optional(k_depth_format) : std::nullopt,
        },
        FogShader::TrailsVertex, FogShader::Trails);
    if (!trails.has_value()) {
        return trails.error();
    }
    made.trails = std::move(trails).value();
    // Trails of particles moved on the GPU (ADR 0066): each instance a particle's trail, built from
    // the module's buffer in the vertex shader.
    if (device.supports_compute() && device.supports_vertex_storage()) {
        const core::Result<rhi::ShaderHandle> gpu_vertex =
            shader("trails_gpu.vert", rhi::ShaderStage::Vertex);
        if (!gpu_vertex.has_value()) {
            return gpu_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> gpu_fragment =
            shader("trails_gpu.frag", rhi::ShaderStage::Fragment);
        if (!gpu_fragment.has_value()) {
            return gpu_fragment.error();
        }
        constexpr std::array k_ribbon_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, 0},
        };
        core::Result<OwnedPipeline> gpu_trails = scene_pipeline(
            rhi::PipelineDesc{
                .vertex_shader = gpu_vertex.value(),
                .fragment_shader = gpu_fragment.value(),
                .vertex_stride = sizeof(core::Vec2),
                .attributes = k_ribbon_attributes,
                .blend = rhi::BlendMode::PremultipliedAlpha,
                .depth_write = false,
                .cull = rhi::CullMode::None,
                .color_target = hdr,
                .depth_target = hdr.has_value() ? std::optional(k_depth_format) : std::nullopt,
            },
            FogShader::GpuTrailsVertex, FogShader::GpuTrails);
        if (!gpu_trails.has_value()) {
            return gpu_trails.error();
        }
        made.trails_gpu = std::move(gpu_trails).value();
    }

    if (m_project.shadow_resolution > 0) {
        const core::Result<rhi::ShaderHandle> shadow_vertex =
            shader("shadow.vert", rhi::ShaderStage::Vertex);
        if (!shadow_vertex.has_value()) {
            return shadow_vertex.error();
        }
        // Depth only. Both faces, since a model's faces needn't make a closed shape, with a bias
        // that grows with the slope, against surfaces shadowing themselves.
        core::Result<OwnedPipeline> shadow = pipeline(rhi::PipelineDesc{
            .vertex_shader = shadow_vertex.value(),
            .vertex_stride = sizeof(MeshVertex),
            .attributes = std::span(k_attributes).first(1),
            .instance_stride = sizeof(InstanceData),
            .instance_attributes = std::span(k_shadow_instance_attributes).first(4),
            .cull = rhi::CullMode::None,
            .depth_bias = 1.0f,
            .slope_depth_bias = 1.5f,
            .depth_target = k_depth_format,
        });
        if (!shadow.has_value()) {
            return shadow.error();
        }
        made.shadow = std::move(shadow).value();

        // Cut-out casters: the position and texture coordinates, and of each instance its model
        // matrix, its alpha cutoff in the normals' first column, and its base color.
        const core::Result<rhi::ShaderHandle> masked_vertex =
            shader("shadow_masked.vert", rhi::ShaderStage::Vertex);
        if (!masked_vertex.has_value()) {
            return masked_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> masked_shadow_fragment =
            shader("shadow_masked.frag", rhi::ShaderStage::Fragment);
        if (!masked_shadow_fragment.has_value()) {
            return masked_shadow_fragment.error();
        }
        static constexpr std::array k_masked_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float3, offsetof(MeshVertex, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(MeshVertex, uv)},
        };
        static constexpr std::array k_masked_instance_attributes{
            rhi::VertexAttribute{2, rhi::VertexFormat::Float4, offsetof(InstanceData, model)},
            rhi::VertexAttribute{3, rhi::VertexFormat::Float4,
                                 offsetof(InstanceData, model) + sizeof(Vec4)},
            rhi::VertexAttribute{4, rhi::VertexFormat::Float4,
                                 offsetof(InstanceData, model) + 2 * sizeof(Vec4)},
            rhi::VertexAttribute{5, rhi::VertexFormat::Float4,
                                 offsetof(InstanceData, model) + 3 * sizeof(Vec4)},
            rhi::VertexAttribute{6, rhi::VertexFormat::Float4, offsetof(InstanceData, normals)},
            rhi::VertexAttribute{7, rhi::VertexFormat::Float4, offsetof(InstanceData, base_color)},
        };
        core::Result<OwnedPipeline> shadow_masked = pipeline(rhi::PipelineDesc{
            .vertex_shader = masked_vertex.value(),
            .fragment_shader = masked_shadow_fragment.value(),
            .vertex_stride = sizeof(MeshVertex),
            .attributes = k_masked_attributes,
            .instance_stride = sizeof(InstanceData),
            .instance_attributes = k_masked_instance_attributes,
            .cull = rhi::CullMode::None,
            .depth_bias = 1.0f,
            .slope_depth_bias = 1.5f,
            .depth_target = k_depth_format,
        });
        if (!shadow_masked.has_value()) {
            return shadow_masked.error();
        }
        made.shadow_masked = std::move(shadow_masked).value();

        // Both again for skinned casters, with the vertices' joints and weights after the
        // instance's inputs.
        const core::Result<rhi::ShaderHandle> skinned_shadow_vertex =
            shader("shadow_skinned.vert", rhi::ShaderStage::Vertex);
        if (!skinned_shadow_vertex.has_value()) {
            return skinned_shadow_vertex.error();
        }
        static constexpr std::array k_shadow_skinned_attributes{
            k_attributes[0],
            rhi::VertexAttribute{5, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, joints)},
            rhi::VertexAttribute{6, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, weights)},
        };
        core::Result<OwnedPipeline> shadow_skinned = pipeline(rhi::PipelineDesc{
            .vertex_shader = skinned_shadow_vertex.value(),
            .vertex_stride = sizeof(MeshVertex),
            .attributes = k_shadow_skinned_attributes,
            .instance_stride = sizeof(InstanceData),
            .instance_attributes = std::span(k_shadow_instance_attributes).first(4),
            .cull = rhi::CullMode::None,
            .depth_bias = 1.0f,
            .slope_depth_bias = 1.5f,
            .depth_target = k_depth_format,
        });
        if (!shadow_skinned.has_value()) {
            return shadow_skinned.error();
        }
        made.shadow_skinned = std::move(shadow_skinned).value();

        const core::Result<rhi::ShaderHandle> masked_skinned_shadow_vertex =
            shader("shadow_masked_skinned.vert", rhi::ShaderStage::Vertex);
        if (!masked_skinned_shadow_vertex.has_value()) {
            return masked_skinned_shadow_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> masked_skinned_shadow_fragment =
            shader("shadow_masked_skinned.frag", rhi::ShaderStage::Fragment);
        if (!masked_skinned_shadow_fragment.has_value()) {
            return masked_skinned_shadow_fragment.error();
        }
        static constexpr std::array k_masked_skinned_attributes{
            k_masked_attributes[0], k_masked_attributes[1],
            rhi::VertexAttribute{8, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, joints)},
            rhi::VertexAttribute{9, rhi::VertexFormat::UByte4Norm, offsetof(MeshVertex, weights)},
        };
        core::Result<OwnedPipeline> shadow_masked_skinned = pipeline(rhi::PipelineDesc{
            .vertex_shader = masked_skinned_shadow_vertex.value(),
            .fragment_shader = masked_skinned_shadow_fragment.value(),
            .vertex_stride = sizeof(MeshVertex),
            .attributes = k_masked_skinned_attributes,
            .instance_stride = sizeof(InstanceData),
            .instance_attributes = k_masked_instance_attributes,
            .cull = rhi::CullMode::None,
            .depth_bias = 1.0f,
            .slope_depth_bias = 1.5f,
            .depth_target = k_depth_format,
        });
        if (!shadow_masked_skinned.has_value()) {
            return shadow_masked_skinned.error();
        }
        made.shadow_masked_skinned = std::move(shadow_masked_skinned).value();

        // A square of the map cleared to the far plane, whatever it held, before it is drawn again
        // while the rest of the map keeps what it has (ADR 0061).
        const core::Result<rhi::ShaderHandle> clear_vertex =
            shader("shadow_clear.vert", rhi::ShaderStage::Vertex);
        if (!clear_vertex.has_value()) {
            return clear_vertex.error();
        }
        static constexpr std::array k_clear_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ScreenVertex, position)}};
        core::Result<OwnedPipeline> shadow_clear = pipeline(rhi::PipelineDesc{
            .vertex_shader = clear_vertex.value(),
            .vertex_stride = sizeof(ScreenVertex),
            .attributes = k_clear_attributes,
            .depth_compare = rhi::DepthCompare::Always,
            .cull = rhi::CullMode::None,
            .depth_target = k_depth_format,
        });
        if (!shadow_clear.has_value()) {
            return shadow_clear.error();
        }
        made.shadow_clear = std::move(shadow_clear).value();
    }

    if (hdr.has_value()) {
        const core::Result<rhi::ShaderHandle> tone_vertex =
            shader(std::format("{}tonemap.vert", k_lit_shaders), rhi::ShaderStage::Vertex);
        if (!tone_vertex.has_value()) {
            return tone_vertex.error();
        }
        const core::Result<rhi::ShaderHandle> tone_fragment =
            shader(std::format("{}tonemap.frag", k_lit_shaders), rhi::ShaderStage::Fragment);
        if (!tone_fragment.has_value()) {
            return tone_fragment.error();
        }
        constexpr std::array k_screen_attributes{
            rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ScreenVertex, position)},
            rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(ScreenVertex, uv)},
        };
        core::Result<OwnedPipeline> tone_map = pipeline(rhi::PipelineDesc{
            .vertex_shader = tone_vertex.value(),
            .fragment_shader = tone_fragment.value(),
            .vertex_stride = sizeof(ScreenVertex),
            .attributes = k_screen_attributes,
            .depth_test = false,
            .cull = rhi::CullMode::None,
        });
        if (!tone_map.has_value()) {
            return tone_map.error();
        }
        made.tone_map = std::move(tone_map).value();
        if (m_generator != nullptr) {
            core::Result<OwnedPipeline> frame = pipeline(rhi::PipelineDesc{
                .vertex_shader = tone_vertex.value(),
                .fragment_shader = tone_fragment.value(),
                .vertex_stride = sizeof(ScreenVertex),
                .attributes = k_screen_attributes,
                .depth_test = false,
                .cull = rhi::CullMode::None,
                .color_target = k_filter_format,
            });
            if (!frame.has_value()) {
                return frame.error();
            }
            made.tone_map_frame = std::move(frame).value();
        }
        if (m_upscaler != nullptr) {
            core::Result<OwnedPipeline> picture = pipeline(rhi::PipelineDesc{
                .vertex_shader = tone_vertex.value(),
                .fragment_shader = tone_fragment.value(),
                .vertex_stride = sizeof(ScreenVertex),
                .attributes = k_screen_attributes,
                .depth_test = false,
                .cull = rhi::CullMode::None,
                .color_target = k_picture_format,
            });
            if (!picture.has_value()) {
                return picture.error();
            }
            made.tone_map_picture = std::move(picture).value();
        }

        if (m_project.bloom) {
            for (const auto& [name, blend, out] :
                 {std::tuple{"bloom_down", rhi::BlendMode::Opaque, &made.bloom_down},
                  std::tuple{"bloom_up", rhi::BlendMode::PremultipliedAlpha, &made.bloom_up}}) {
                const core::Result<rhi::ShaderHandle> vertex_shader =
                    shader(std::format("{}.vert", name), rhi::ShaderStage::Vertex);
                if (!vertex_shader.has_value()) {
                    return vertex_shader.error();
                }
                const core::Result<rhi::ShaderHandle> fragment_shader =
                    shader(std::format("{}.frag", name), rhi::ShaderStage::Fragment);
                if (!fragment_shader.has_value()) {
                    return fragment_shader.error();
                }
                core::Result<OwnedPipeline> bloom = pipeline(rhi::PipelineDesc{
                    .vertex_shader = vertex_shader.value(),
                    .fragment_shader = fragment_shader.value(),
                    .vertex_stride = sizeof(ScreenVertex),
                    .attributes = k_screen_attributes,
                    .blend = blend,
                    .depth_test = false,
                    .cull = rhi::CullMode::None,
                    .color_target = hdr,
                });
                if (!bloom.has_value()) {
                    return bloom.error();
                }
                *out = std::move(bloom).value();
            }
        }
    }

    const core::Result<rhi::ShaderHandle> sky_vertex =
        shader("sky.vert", rhi::ShaderStage::Vertex);
    if (!sky_vertex.has_value()) {
        return sky_vertex.error();
    }
    const core::Result<rhi::ShaderHandle> sky_fragment =
        shader("sky.frag", rhi::ShaderStage::Fragment);
    if (!sky_fragment.has_value()) {
        return sky_fragment.error();
    }
    constexpr std::array k_sky_attributes{
        rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ScreenVertex, position)},
        rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(ScreenVertex, uv)},
    };
    core::Result<OwnedPipeline> sky = scene_pipeline(
        rhi::PipelineDesc{
            .vertex_shader = sky_vertex.value(),
            .fragment_shader = sky_fragment.value(),
            .vertex_stride = sizeof(ScreenVertex),
            .attributes = k_sky_attributes,
            // Behind everything, so only pixels nothing covers are shaded.
            .depth_test = true,
            .depth_write = false,
            .cull = rhi::CullMode::None,
            .color_target = hdr,
            .depth_target = hdr.has_value() ? std::optional(k_depth_format) : std::nullopt,
        },
        std::nullopt, FogShader::Sky);
    if (!sky.has_value()) {
        return sky.error();
    }
    made.sky = std::move(sky).value();
    if constexpr (k_hd) {
        if (const core::Result<void> hd_made = make_hd_pipelines(read_file, made);
            !hd_made.has_value()) {
            return hd_made.error();
        }
    }
    return made;
}

core::Result<void> ForwardRenderer::make_hd_pipelines(const FileReader& read_file,
                                                      Pipelines& made) {
    const auto shader = [&](std::string_view name, rhi::ShaderStage stage,
                            bool newer = false) -> core::Result<rhi::ShaderHandle> {
        core::Result<OwnedShader> loaded = load_shader(read_file, name, stage, newer);
        if (!loaded.has_value()) {
            return loaded.error();
        }
        made.shaders.push_back(std::move(loaded).value());
        return made.shaders.back().get();
    };
    const auto pipeline = [&](std::string_view name, rhi::PipelineDesc desc,
                              std::span<OwnedPipeline* const> out) -> core::Result<void> {
        const core::Result<rhi::ShaderHandle> vertex =
            shader(std::format("{}.vert", name), rhi::ShaderStage::Vertex);
        if (!vertex.has_value()) {
            return vertex.error();
        }
        const core::Result<rhi::ShaderHandle> fragment =
            shader(std::format("{}.frag", name), rhi::ShaderStage::Fragment);
        if (!fragment.has_value()) {
            return fragment.error();
        }
        desc.vertex_shader = vertex.value();
        desc.fragment_shader = fragment.value();
        // The second, where there is one, for double-sided parts.
        for (OwnedPipeline* const kept : out) {
            core::Result<OwnedPipeline> created = make_pipeline(desc, made);
            if (!created.has_value()) {
                return created.error();
            }
            *kept = std::move(created).value();
            desc.cull = rhi::CullMode::None;
        }
        return {};
    };

    if (m_device->supports_compute() && m_device->supports_indirect_draws()) {
        for (const auto& [name, kept] :
             {std::pair{"hd_crowd_draws_compute.comp", &made.crowd_draws},
              std::pair{"hd_crowd_compute.comp", &made.crowd}}) {
            const core::Result<rhi::ShaderHandle> code = shader(name, rhi::ShaderStage::Compute);
            if (!code.has_value()) {
                return code.error();
            }
            const core::Result<rhi::PipelineHandle> created =
                m_device->create_compute_pipeline(code.value());
            if (!created.has_value()) {
                return created.error();
            }
            *kept = OwnedPipeline(*m_device, created.value());
        }
    }

    if (m_ray_scene != nullptr) {
        const core::Result<rhi::ShaderHandle> code =
            shader("hd_skin_rays_compute.comp", rhi::ShaderStage::Compute);
        if (!code.has_value()) {
            return code.error();
        }
        const core::Result<rhi::PipelineHandle> created =
            m_device->create_compute_pipeline(code.value());
        if (!created.has_value()) {
            return created.error();
        }
        made.move_vertices = OwnedPipeline(*m_device, created.value());
    }

    LitPipelines& first = made.prepass;
    for (const auto& [name, skinned, sided] :
         {std::tuple{"hd_prepass", false, &first.forward},
          std::tuple{"hd_prepass_masked", false, &first.masked},
          std::tuple{"hd_prepass_skinned", true, &first.forward_skinned},
          std::tuple{"hd_prepass_masked_skinned", true, &first.masked_skinned}}) {
        if (!m_prepass) {
            break;
        }
        const std::array<OwnedPipeline*, 2> out{&sided->one_sided, &sided->double_sided};
        const core::Result<void> created = pipeline(
            name,
            rhi::PipelineDesc{
                .vertex_stride = sizeof(MeshVertex),
                .attributes = skinned ? std::span<const rhi::VertexAttribute>(k_skinned_attributes)
                                      : std::span<const rhi::VertexAttribute>(k_attributes),
                .instance_stride = sizeof(InstanceData),
                .instance_attributes = k_instance_attributes,
                .color_target = k_motion_format,
                .depth_target = k_depth_format,
            },
            out);
        if (!created.has_value()) {
            return created;
        }
    }

    for (const auto& [name, kept] : {std::pair{"hd_prepass", &first.forward_clusters},
                                     std::pair{"hd_prepass_masked", &first.masked_clusters}}) {
        if (!m_prepass || !m_clusters) {
            break;
        }
        const core::Result<rhi::ShaderHandle> task =
            shader(std::format("{}_clusters.task", name), rhi::ShaderStage::Task);
        if (!task.has_value()) {
            return task.error();
        }
        const core::Result<rhi::ShaderHandle> mesh =
            shader(std::format("{}_clusters.mesh", name), rhi::ShaderStage::Mesh);
        if (!mesh.has_value()) {
            return mesh.error();
        }
        const core::Result<rhi::ShaderHandle> fragment =
            shader(std::format("{}.frag", name), rhi::ShaderStage::Fragment, true);
        if (!fragment.has_value()) {
            return fragment.error();
        }
        rhi::PipelineDesc desc{
            .fragment_shader = fragment.value(),
            .task_shader = task.value(),
            .mesh_shader = mesh.value(),
            .color_target = k_motion_format,
            .depth_target = k_depth_format,
        };
        for (OwnedPipeline* const made_one : {&kept->one_sided, &kept->double_sided}) {
            core::Result<OwnedPipeline> created = make_pipeline(desc, made);
            if (!created.has_value()) {
                return created.error();
            }
            *made_one = std::move(created).value();
            desc.cull = rhi::CullMode::None;
        }
    }

    constexpr std::array k_screen_attributes{
        rhi::VertexAttribute{0, rhi::VertexFormat::Float2, offsetof(ScreenVertex, position)},
        rhi::VertexAttribute{1, rhi::VertexFormat::Float2, offsetof(ScreenVertex, uv)},
    };
    const bool reflects = m_ray_scene != nullptr && m_project.ray_reflections;
    const bool bounces_light = m_ray_scene != nullptr && m_project.ray_light;
    for (const auto& [name, wanted, format, kept] :
         {std::tuple{"hd_shadow_rays", m_ray_scene != nullptr, k_occlusion_format,
                     &made.shadow_rays},
          std::tuple{"hd_shadow_blur_rays", m_ray_scene != nullptr, k_occlusion_format,
                     &made.shadow_blur},
          std::tuple{"hd_ray_surface_rays", reflects, k_history_format, &made.ray_surface},
          std::tuple{"hd_mirror_rays", reflects, k_history_format, &made.mirror},
          std::tuple{"hd_mirror_sum_rays", reflects, k_history_format, &made.mirror_sum},
          std::tuple{"hd_light_rays", bounces_light, k_history_format, &made.bounce_light},
          std::tuple{"hd_light_sum_rays", bounces_light, k_history_format, &made.bounce_light_sum},
          std::tuple{"hd_light_smooth_rays", bounces_light, k_history_format,
                     &made.bounce_light_smooth},
          std::tuple{"hd_bounces_rays", reflects || bounces_light, k_history_format, &made.bounces},
          std::tuple{"hd_ambient_occlusion", m_project.ambient_occlusion, k_occlusion_format,
                     &made.occlusion},
          std::tuple{"hd_ambient_occlusion_blur", m_project.ambient_occlusion, k_occlusion_format,
                     &made.occlusion_blur},
          std::tuple{"hd_temporal", m_project.temporal, k_history_format, &made.temporal},
          std::tuple{"hd_last_scene", m_project.screen_reflections || reflects || bounces_light,
                     k_history_format, &made.last_scene},
          std::tuple{"hd_last_scene", m_project.hdr_format.has_value(), k_history_format,
                     &made.scene_copy},
          std::tuple{"hd_fog_light", m_project.volumetric_fog, k_fog_format, &made.fog_light},
          std::tuple{"hd_fog_sum", m_project.volumetric_fog, k_fog_format, &made.fog_sum},
          std::tuple{"hd_light_pattern", m_device->supports_render_target(k_pattern_format),
                     k_pattern_format, &made.light_pattern}}) {
        if (!wanted) {
            continue;
        }
        const std::array<OwnedPipeline*, 1> out{kept};
        const core::Result<void> created = pipeline(name,
                                                    rhi::PipelineDesc{
                                                        .vertex_stride = sizeof(ScreenVertex),
                                                        .attributes = k_screen_attributes,
                                                        .depth_test = false,
                                                        .cull = rhi::CullMode::None,
                                                        .color_target = format,
                                                    },
                                                    out);
        if (!created.has_value()) {
            return created;
        }
    }

    static constexpr std::array k_box_attributes{
        rhi::VertexAttribute{0, rhi::VertexFormat::Float3, 0}};
    for (const auto& [name, kept] :
         {std::pair{"hd_water", &made.water}, std::pair{"hd_water_fog", &made.water_fog}}) {
        // Its waves are mostly for scenes with a wide range of light, and need a copy of it.
        if (!m_project.hdr_format.has_value()) {
            break;
        }
        const std::array<OwnedPipeline*, 1> out{kept};
        const core::Result<void> created =
            pipeline(name,
                     rhi::PipelineDesc{.vertex_stride = sizeof(Vec3),
                                       .attributes = k_box_attributes,
                                       .cull = rhi::CullMode::None,
                                       .color_target = m_project.hdr_format,
                                       .depth_target = k_depth_format},
                     out);
        if (!created.has_value()) {
            return created;
        }
    }
    if (m_project.hdr_format.has_value() && !m_water_grid.exists()) {
        const core::Result<void> grid = make_water_grid();
        if (!grid.has_value()) {
            return grid;
        }
    }
    static constexpr std::array k_decal_attributes = [] {
        std::array<rhi::VertexAttribute, sizeof(DecalInstance) / sizeof(Vec4)> attributes{};
        for (std::uint32_t index = 0; index < attributes.size(); ++index) {
            attributes[index] =
                rhi::VertexAttribute{index + 1, rhi::VertexFormat::Float4,
                                     index * static_cast<std::uint32_t>(sizeof(Vec4))};
        }
        return attributes;
    }();
    for (const auto& [name, kept] : {std::pair{"hd_decal_color", &made.decal_color},
                                     std::pair{"hd_decal_surface", &made.decal_surface}}) {
        if (!m_project.decals) {
            break;
        }
        const std::array<OwnedPipeline*, 1> out{kept};
        const core::Result<void> created = pipeline(name,
                                                    rhi::PipelineDesc{
                                                        .vertex_stride = sizeof(Vec3),
                                                        .attributes = k_box_attributes,
                                                        .instance_stride = sizeof(DecalInstance),
                                                        .instance_attributes = k_decal_attributes,
                                                        .blend = rhi::BlendMode::PremultipliedAlpha,
                                                        .depth_test = false,
                                                        .cull = rhi::CullMode::Front,
                                                        .color_target = k_decal_format,
                                                    },
                                                    out);
        if (!created.has_value()) {
            return created;
        }
    }
    return {};
}

void ForwardRenderer::fit_hdr_targets(platform::SurfaceSize size) {
    if (size == m_hdr_size && m_hdr_color.exists()) {
        return;
    }
    // Made between passes, before anything this frame reads the old ones.
    m_hdr_color.reset();
    m_hdr_depth.reset();
    m_hdr_size = {};
    if (size.width == 0 || size.height == 0) {
        return;
    }
    const auto make = [&](rhi::TextureFormat format) -> OwnedTexture {
        const core::Result<rhi::TextureHandle> texture = m_device->create_texture(
            rhi::TextureDesc{.width = size.width, .height = size.height, .format = format,
                             .render_target = true},
            {});
        if (!texture.has_value()) {
            DREAM_LOG_ERROR("Could not make the renderer's HDR target: {}",
                            texture.error().message);
            return {};
        }
        return OwnedTexture(*m_device, texture.value());
    };
    m_hdr_color = make(*m_settings.hdr_format);
    m_hdr_depth = make(k_depth_format);
    if (!m_hdr_color.exists() || !m_hdr_depth.exists()) {
        m_hdr_color.reset();
        m_hdr_depth.reset();
        return;
    }
    m_hdr_size = size;

    if constexpr (k_hd) {
        make_hd_targets(size);
    }
    m_bloom.clear();
    m_bloom_sizes.clear();
    if (m_settings.bloom) {
        // The first image is a quarter of the scene's size, which halves bloom's cost on phones
        // against starting at half, with no difference to see in a glow this soft.
        platform::SurfaceSize level{size.width * 2, size.height * 2};
        while (m_bloom.size() < k_max_bloom_levels && level.width >= 16 && level.height >= 16) {
            level = platform::SurfaceSize{level.width / (m_bloom.empty() ? 8 : 2),
                                          level.height / (m_bloom.empty() ? 8 : 2)};
            const core::Result<rhi::TextureHandle> texture = m_device->create_texture(
                rhi::TextureDesc{.width = level.width,
                                 .height = level.height,
                                 .format = *m_settings.hdr_format,
                                 .render_target = true},
                {});
            if (!texture.has_value()) {
                DREAM_LOG_WARNING("No bloom: {}", texture.error().message);
                m_bloom.clear();
                m_bloom_sizes.clear();
                break;
            }
            m_bloom.emplace_back(*m_device, texture.value());
            m_bloom_sizes.push_back(level);
        }
    }
}

bool ForwardRenderer::prepare_picture(platform::SurfaceSize window) {
    if (m_upscaler == nullptr || !m_pipelines->tone_map_picture.exists() || m_hdr_size == window ||
        m_hdr_size == m_picture_failed) {
        m_picture.reset();
        m_picture_size = {};
        return false;
    }
    if (m_picture_size == m_hdr_size) {
        return true;
    }
    m_picture.reset();
    m_picture_size = {};
    const core::Result<rhi::TextureHandle> made =
        m_device->create_texture(rhi::TextureDesc{.width = m_hdr_size.width,
                                                  .height = m_hdr_size.height,
                                                  .format = k_picture_format,
                                                  .generate_mipmaps = false,
                                                  .render_target = true},
                                 {});
    if (!made.has_value()) {
        // Asked once for each size, not in every frame.
        m_picture_failed = m_hdr_size;
        DREAM_LOG_WARNING("The scene is stretched, not upscaled: {}", made.error().message);
        return false;
    }
    m_picture = OwnedTexture(*m_device, made.value());
    m_picture_size = m_hdr_size;
    return true;
}

bool ForwardRenderer::prepare_generated(platform::SurfaceSize window, bool prepass) {
    if (m_generator == nullptr || !m_settings.generates || !prepass ||
        !m_pipelines->tone_map_frame.exists() || window == m_frames_failed ||
        !(m_settings.only_generated || m_device->supports_frame_pairs())) {
        m_frames = {};
        m_frames_size = {};
        m_last_frame_usable = false;
        return false;
    }
    if (m_frames_size == window) {
        return true;
    }
    m_frames = {};
    m_frames_size = window;
    m_last_frame_usable = false;
    for (OwnedTexture& frame : m_frames) {
        frame = make_target(window, k_filter_format);
        if (!frame.exists()) {
            // Asked once for each size, not in every frame.
            m_frames_failed = window;
            m_frames = {};
            m_frames_size = {};
            return false;
        }
    }
    return true;
}

bool ForwardRenderer::draw_sky(rhi::CommandList& commands, const Frame& frame,
                               std::span<const std::byte> uniforms) {
    if (!frame.environment.has_value() || !frame.environment->background ||
        !frame.environment->radiance.is_valid() || !m_pipelines->sky.exists()) {
        return false;
    }
    const std::optional<Mat4> clip_to_world = core::inverse(frame.view->view_projection);
    if (!clip_to_world.has_value()) {
        return false;
    }
    const Environment& environment = *frame.environment;
    const SkyConstants constants{
        .clip_to_world = clip_to_world->columns,
        .eye = extend(frame.view->eye, environment.sun_radius * environment.sun_radius),
        .environment = Vec4{environment.intensity, 0.0f, std::cos(environment.rotation),
                            std::sin(environment.rotation)},
        .to_sun = extend(environment.to_sun, 0.0f),
        .sun_light = extend(environment.sun_light, 0.0f)};
    bind(commands, m_pipelines->sky.get());
    if (m_fog_in_frame) {
        commands.set_uniforms(uniforms);
    }
    commands.bind_texture(k_environment_slot, environment.radiance);
    commands.push_constants(std::as_bytes(std::span(&constants, 1)));
    commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                           static_cast<std::uint32_t>(k_screen_triangle.size()));
    return true;
}

void ForwardRenderer::draw_bloom(rhi::CommandList& commands, rhi::TextureHandle scene) {
    if (m_bloom.empty() || !m_pipelines->bloom_down.exists() || !m_pipelines->bloom_up.exists()) {
        return;
    }
    DREAM_PROFILE_ZONE("Bloom");
    const auto texel = [](platform::SurfaceSize size) {
        return core::Vec2{1.0f / static_cast<float>(size.width),
                          1.0f / static_cast<float>(size.height)};
    };
    const auto pass = [&](rhi::TextureHandle target, bool keep, rhi::PipelineHandle pipeline,
                          rhi::TextureHandle source, Vec4 settings) {
        commands.begin_render_pass(rhi::RenderTargets{
            .color = target,
            .clear_color = keep ? std::nullopt : std::optional(rhi::ClearColor{}),
            .clear_depth = std::nullopt});
        commands.bind_pipeline(pipeline);
        commands.bind_texture(1, source);
        const BloomConstants constants{.settings = settings};
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                               static_cast<std::uint32_t>(k_screen_triangle.size()));
        commands.end_render_pass();
    };
    // Halving, from the scene down, keeping only what is above the threshold at the first step,
    // which quarters it: its taps are twice as far apart, to cover the scene.
    for (std::size_t level = 0; level < m_bloom.size(); ++level) {
        const bool first = level == 0;
        const core::Vec2 step = first ? texel(m_hdr_size) * 2.0f : texel(m_bloom_sizes[level - 1]);
        pass(m_bloom[level].get(), false, m_pipelines->bloom_down.get(),
             first ? scene : m_bloom[level - 1].get(),
             Vec4{step.x, step.y, m_settings.bloom_threshold, first ? 1.0f : 0.0f});
    }
    // Each smaller image added to the next larger. Tone mapping adds the largest to the scene.
    for (std::size_t level = m_bloom.size() - 1; level > 0; --level) {
        const core::Vec2 step = texel(m_bloom_sizes[level]);
        pass(m_bloom[level - 1].get(), true, m_pipelines->bloom_up.get(), m_bloom[level].get(),
             Vec4{step.x, step.y, 1.0f, 0.0f});
    }
}

void ForwardRenderer::prepare_meshes(const Frame& frame, bool boxes) {
    const std::span<const MeshDraw> meshes = frame.meshes;
    m_chosen.resize(meshes.size());
    m_instances.resize(meshes.size());
    m_world_bounds.resize(boxes ? meshes.size() : 0);

    // For a part's size on screen: the projection's vertical scale, which is the length of the
    // view-projection matrix's second row, as look_at's rows are unit length.
    const bool lods = m_settings.lod_error > 0.0f && frame.view.has_value() && boxes;
    float pixels_per_unit = 0.0f;
    if (lods) {
        const Mat4& matrix = frame.view->view_projection;
        const Vec3 row{matrix.columns[0].y, matrix.columns[1].y, matrix.columns[2].y};
        pixels_per_unit = core::length(row) * static_cast<float>(frame.size.height) * 0.5f;
    }

    std::optional<Mat4> normals_for;
    Mat4 normals;
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        const MeshDraw& mesh = meshes[index];
        if (boxes) {
            m_world_bounds[index] = core::transformed(mesh.model, mesh.bounds);
        }

        // The parts of one model share its matrix, so its normals are worked out once.
        if (!normals_for.has_value() || std::memcmp(&*normals_for, &mesh.model, sizeof(Mat4)) != 0) {
            const std::optional<Mat4> inverted = core::inverse(mesh.model);
            normals = inverted.has_value() ? core::transpose(*inverted) : mesh.model;
            normals_for = mesh.model;
        }
        m_instances[index] = InstanceData{
            .model = mesh.model.columns,
            // The first column's w, otherwise unused, carries the alpha cutoff.
            .normals = {Vec4{normals.columns[0].x, normals.columns[0].y, normals.columns[0].z,
                             mesh.material.alpha_cutoff},
                        normals.columns[1], normals.columns[2]},
            .base_color = mesh.material.base_color,
            .material = Vec4{mesh.material.metallic, mesh.material.roughness,
                             mesh.material.normal_scale, mesh.material.occlusion_strength},
            .emissive = extend(mesh.material.emissive, material_features(mesh.material)),
        };

        // The entity's own numbers for the game's shader ride in columns' w that nothing else uses.
        if (mesh.shader != 0) {
            m_instances[index].normals[1].w = mesh.entity_values.x;
            m_instances[index].normals[2].w = mesh.entity_values.y;
            m_instances[index].model[1].w = mesh.more_entity_values.x;
            m_instances[index].model[2].w = mesh.more_entity_values.y;
        }

        // The simplest version whose error stays under the limit on screen, at the part's nearest
        // point to the camera.
        Chosen chosen{mesh.first_index, mesh.index_count, false};
        const core::Aabb& box = boxes ? m_world_bounds[index] : mesh.bounds;
        if (lods && !mesh.lods.empty() && !box.empty()) {
            const Vec3 eye = frame.view->eye;
            const Vec3 nearest{std::clamp(eye.x, box.min.x, box.max.x),
                               std::clamp(eye.y, box.min.y, box.max.y),
                               std::clamp(eye.z, box.min.z, box.max.z)};
            const float distance = core::length(nearest - eye);
            if (distance > 0.0f) {
                float scale = 0.0f;
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const Vec4& column = mesh.model.columns[axis];
                    scale = std::max(scale, core::length(Vec3{column.x, column.y, column.z}));
                }
                for (const MeshLod& lod : mesh.lods) {
                    if (lod.error * scale * pixels_per_unit / distance > m_settings.lod_error) {
                        break;
                    }
                    chosen = Chosen{lod.first_index, lod.index_count, true};
                }
            }
        }
        m_chosen[index] = chosen;
    }
}

std::optional<std::uint64_t> ForwardRenderer::caster_signature(const Frame& frame,
                                                               const Mat4& view_projection) const {
    const std::span<const MeshDraw> meshes = frame.meshes;
    const bool cull = m_settings.culling && m_world_bounds.size() == meshes.size();
    const core::Frustum seen = core::frustum_from(view_projection);
    // FNV-1a over what decides each caster's drawing.
    std::uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&](std::uint32_t value) {
        for (int byte = 0; byte < 4; ++byte) {
            hash ^= (value >> (byte * 8)) & 0xFFU;
            hash *= 1099511628211ULL;
        }
    };
    const auto mix_float = [&](float value) { mix(std::bit_cast<std::uint32_t>(value)); };
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        const MeshDraw& mesh = meshes[index];
        if (!in_pass(mesh, Pass::Shadow) && !in_pass(mesh, Pass::ShadowMasked)) {
            continue;
        }
        if (cull && !core::intersects(seen, m_world_bounds[index])) {
            continue;
        }
        if (!mesh.joint_matrices.empty() || mesh.reshaped) {
            return std::nullopt;
        }
        if (casts_material_shadow(mesh)) {
            if (mesh.shader_moves) {
                return std::nullopt;
            }
            mix(mesh.shader);
            for (const std::byte value : mesh.shader_parameters) {
                hash = (hash ^ static_cast<std::uint64_t>(value)) * 1099511628211ULL;
            }
            mix_float(mesh.entity_values.x);
            mix_float(mesh.entity_values.y);
            mix_float(mesh.more_entity_values.x);
            mix_float(mesh.more_entity_values.y);
        }
        mix(static_cast<std::uint32_t>(index));
        mix(mesh.vertices.index);
        mix(mesh.vertices.generation);
        mix(mesh.indices.index);
        mix(mesh.indices.generation);
        mix(m_chosen[index].first_index);
        mix(m_chosen[index].index_count);
        for (const Vec4& column : mesh.model.columns) {
            mix_float(column.x);
            mix_float(column.y);
            mix_float(column.z);
            mix_float(column.w);
        }
        mix(static_cast<std::uint32_t>(mesh.material.alpha_mode));
        mix_float(mesh.material.alpha_cutoff);
        mix_float(mesh.material.base_color.w);
        mix(mesh.material.base_color_texture.index);
        mix(mesh.material.base_color_texture.generation);
    }
    for (const Crowd& crowd : draws_crowds() ? frame.crowds : std::span<const Crowd>{}) {
        const MeshDraw& mesh = crowd.mesh;
        if (!in_pass(mesh, Pass::Shadow) && !in_pass(mesh, Pass::ShadowMasked)) {
            continue;
        }
        const bool seen_any = std::ranges::any_of(crowd.cells, [&](const CrowdCell& cell) {
            return core::intersects(seen, cell.bounds) &&
                   distance_to(cell.bounds, m_eye) <
                       crowd.shadow_reach * m_settings.crowd_reach_scale;
        });
        if (!seen_any) {
            continue;
        }
        if (casts_material_shadow(mesh) && mesh.shader_moves) {
            return std::nullopt;
        }
        // Which copies are near enough changes as the camera moves, so every half a meter.
        mix(crowd.copies.index);
        mix(crowd.copies.generation);
        mix(mesh.first_index);
        for (const float along : {m_eye.x, m_eye.y, m_eye.z}) {
            mix_float(std::floor(along * 2.0f));
        }
    }
    return hash;
}

bool ForwardRenderer::prepare_lights(const Frame& frame, FrameStats& stats) {
    const View& view = *frame.view;
    const core::Frustum bounds = core::frustum_from(view.view_projection);

    // The camera's forward direction, through the middle of the near plane, which depth is
    // measured along.
    Vec3 forward{0.0f, 0.0f, -1.0f};
    if (const std::optional<Mat4> clip_to_world = core::inverse(view.view_projection)) {
        const Vec4 middle = *clip_to_world * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
        const Vec3 point = Vec3{middle.x, middle.y, middle.z} * (1.0f / middle.w);
        if (core::length(point - view.eye) > 0.0f) {
            forward = core::normalized(point - view.eye);
        }
    }

    // The lights whose reach is in view, nearest first, up to the limit.
    m_light_order.clear();
    for (std::uint32_t index = 0; index < frame.lights.size(); ++index) {
        const Light& light = frame.lights[index];
        if (!(light.range > 0.0f) || !(light.intensity > 0.0f)) {
            continue;
        }
        const Vec3 reach{light.range, light.range, light.range};
        if (!core::intersects(bounds, core::Aabb{light.position - reach, light.position + reach})) {
            continue;
        }
        const float distance =
            std::max(core::length(light.position - view.eye) - light.range, 0.0f);
        m_light_order.emplace_back(distance, index);
    }
    std::ranges::stable_sort(m_light_order, {}, &std::pair<float, std::uint32_t>::first);
    const auto count = static_cast<std::uint32_t>(
        std::min<std::size_t>(m_light_order.size(), m_settings.max_lights));
    stats.lights = count;
    stats.lights_dropped = static_cast<std::uint32_t>(m_light_order.size()) - count;

    const std::uint32_t cluster_count = k_clusters[0] * k_clusters[1] * k_clusters[2];
    const std::uint32_t cluster_start = k_first_cluster_texel;
    const std::uint32_t index_start = cluster_start + (cluster_count + 1) / 2;
    const float near = std::max(view.z_near, 0.001f);
    const float far = std::max(view.z_far, near * 2.0f);
    // Slices grow with depth, as the screen boxes do: slice = log(depth / near) * scale.
    const float slice_scale = static_cast<float>(k_clusters[2]) / std::log(far / near);

    // Each light's box of clusters, conservatively: its sphere's corners on screen and its depths.
    m_light_reach.clear();
    for (std::uint32_t order = 0; order < count; ++order) {
        const Light& light = frame.lights[m_light_order[order].second];
        LightReach reach{.light = order};
        bool behind = false;
        float low_x = 1.0f;
        float low_y = 1.0f;
        float high_x = -1.0f;
        float high_y = -1.0f;
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 point = light.position + Vec3{(corner & 1) != 0 ? light.range : -light.range,
                                                     (corner & 2) != 0 ? light.range : -light.range,
                                                     (corner & 4) != 0 ? light.range : -light.range};
            const Vec4 clip = view.view_projection * Vec4{point.x, point.y, point.z, 1.0f};
            if (clip.w <= near * 0.5f) {
                behind = true;
                break;
            }
            low_x = std::min(low_x, clip.x / clip.w);
            high_x = std::max(high_x, clip.x / clip.w);
            low_y = std::min(low_y, clip.y / clip.w);
            high_y = std::max(high_y, clip.y / clip.w);
        }
        const auto tile = [](float ndc, std::uint32_t tiles) {
            const float at = (std::clamp(ndc, -1.0f, 1.0f) * 0.5f + 0.5f) * static_cast<float>(tiles);
            return std::min(static_cast<std::uint32_t>(std::max(at, 0.0f)), tiles - 1);
        };
        // A light around or behind the camera may reach anywhere on screen.
        reach.low[0] = behind ? 0 : tile(low_x, k_clusters[0]);
        reach.high[0] = behind ? k_clusters[0] - 1 : tile(high_x, k_clusters[0]);
        reach.low[1] = behind ? 0 : tile(low_y, k_clusters[1]);
        reach.high[1] = behind ? k_clusters[1] - 1 : tile(high_y, k_clusters[1]);
        const float depth = core::dot(light.position - view.eye, forward);
        const auto slice = [&](float z) {
            const float at = std::log(std::max(z, near) / near) * slice_scale;
            return std::min(static_cast<std::uint32_t>(std::max(at, 0.0f)), k_clusters[2] - 1);
        };
        reach.low[2] = slice(depth - light.range);
        reach.high[2] = slice(depth + light.range);
        m_light_reach.push_back(reach);
    }

    // How many lights each cluster has, where its list starts, then the lists, as long as they
    // fit in the texture.
    const auto cluster_of = [](std::uint32_t x, std::uint32_t y, std::uint32_t z) {
        return (z * k_clusters[1] + y) * k_clusters[0] + x;
    };
    m_cluster_counts.assign(cluster_count, 0);
    for (const LightReach& reach : m_light_reach) {
        for (std::uint32_t z = reach.low[2]; z <= reach.high[2]; ++z) {
            for (std::uint32_t y = reach.low[1]; y <= reach.high[1]; ++y) {
                for (std::uint32_t x = reach.low[0]; x <= reach.high[0]; ++x) {
                    ++m_cluster_counts[cluster_of(x, y, z)];
                }
            }
        }
    }
    const std::uint32_t index_room =
        (k_light_texture_width * k_light_texture_height - index_start) * 4;
    m_cluster_starts.assign(cluster_count, 0);
    std::uint32_t total = 0;
    for (std::uint32_t cluster = 0; cluster < cluster_count; ++cluster) {
        m_cluster_starts[cluster] = total;
        m_cluster_counts[cluster] = std::min(m_cluster_counts[cluster], index_room - total);
        total += m_cluster_counts[cluster];
    }
    if (total == index_room && !m_warned_light_lists) {
        DREAM_LOG_WARNING("The lights' cluster lists are full, so some clusters miss lights");
        m_warned_light_lists = true;
    }

    std::ranges::fill(m_light_data, Vec4{});
    m_light_data[0] = Vec4{static_cast<float>(count), static_cast<float>(k_clusters[0]),
                           static_cast<float>(k_clusters[1]), static_cast<float>(k_clusters[2])};
    m_light_data[1] = Vec4{near, slice_scale, static_cast<float>(cluster_start),
                           static_cast<float>(index_start)};
    m_light_data[2] = extend(forward, 0.0f);
    if constexpr (k_hd) {
        prepare_rooms(frame, bounds, stats);
    }
    const ShadowAtlas atlas = shadow_atlas(m_settings);
    m_shadow_views.clear();
    stats.spot_shadows_dropped = 0;
    stats.point_shadows_dropped = 0;
    // Adds a view of a light's shadow, in `square` of the map, and whether to draw it again: not
    // when the square already holds what it would draw (ADR 0061).
    const auto add_view = [&](const LightView& seen, const rhi::ScissorRect& square,
                              CachedSquare& cached) {
        const Mat4 in_atlas = atlas.into(square, seen.view_projection);
        const std::optional<std::uint64_t> signature =
            caster_signature(frame, seen.view_projection);
        const bool keep = m_settings.shadow_cache && !m_shadow_map_fresh && cached.valid &&
                          signature.has_value() && *signature == cached.signature;
        cached.valid = signature.has_value();
        cached.signature = signature.value_or(0);
        m_shadow_views.push_back(ShadowView{seen.view_projection, in_atlas, square, !keep});
    };
    m_shadow_lights.clear();
    std::uint32_t spots_shadowed = 0;
    std::uint32_t points_shadowed = 0;
    for (std::uint32_t order = 0; order < count; ++order) {
        const Light& light = frame.lights[m_light_order[order].second];
        const bool spot = light.type == LightType::Spot;
        const std::size_t at = k_light_header_texels + std::size_t{order} * k_texels_per_light;
        m_light_data[at] = extend(light.position, light.range);
        m_light_data[at + 1] = extend(light.color * light.intensity, spot ? 1.0f : 0.0f);
        m_light_data[at + 2] = extend(spot ? core::normalized(light.direction) : Vec3{},
                                      std::cos(std::max(light.outer_angle, light.inner_angle)));
        m_light_data[at + 3] = Vec4{std::cos(light.inner_angle), 0.0f, 0.0f, 0.0f};
        if constexpr (k_hd) {
            if (spot && light.pattern.is_valid()) {
                if (const std::optional<std::uint32_t> place = pattern_place(light.pattern)) {
                    // How far its right is turned from the one the shader works out, as a share of
                    // a full turn, in the fraction.
                    const Vec3 toward = core::normalized(light.direction);
                    const Vec3 up = std::abs(toward.y) > 0.99f ? Vec3{0.0f, 0.0f, 1.0f}
                                                               : Vec3{0.0f, 1.0f, 0.0f};
                    const Vec3 right = core::normalized(core::cross(toward, up));
                    const float turn =
                        std::atan2(core::dot(light.right, core::cross(right, toward)),
                                   core::dot(light.right, right)) /
                        (2.0f * std::numbers::pi_v<float>);
                    m_light_data[at + 3].w =
                        static_cast<float>(*place + 1) +
                        std::clamp(turn < 0.0f ? turn + 1.0f : turn, 0.0f, 0.999f);
                }
            }
        }
        if (!light.casts_shadows) {
            continue;
        }
        // The nearest lights that cast shadows get them, as many as the map has squares for.
        std::uint32_t& shadowed = spot ? spots_shadowed : points_shadowed;
        if (shadowed >= (spot ? m_settings.spot_shadows : m_settings.point_shadows)) {
            ++(spot ? stats.spot_shadows_dropped : stats.point_shadows_dropped);
            continue;
        }
        ++shadowed;
        m_shadow_lights.push_back(ShadowLight{.order = order, .key = light_key(light)});
    }
    stats.spot_shadows = spots_shadowed;
    stats.point_shadows = points_shadowed;

    // Each takes a slot of the map: the one it had, if it hasn't moved, so what the slot holds can
    // be kept; then the others take the slots left, empty ones first.
    std::array<bool, k_max_spot_shadows> spot_taken{};
    std::array<bool, k_max_point_shadows> point_taken{};
    const auto slots_for = [&](const ShadowLight& shadowed) {
        const bool spot = shadowed.key.values[0] > 0.5f;
        return spot ? std::pair{std::span<LightSlot>(m_spot_slots).first(m_settings.spot_shadows),
                                std::span<bool>(spot_taken)}
                    : std::pair{std::span<LightSlot>(m_point_slots).first(m_settings.point_shadows),
                                std::span<bool>(point_taken)};
    };
    for (ShadowLight& shadowed : m_shadow_lights) {
        const auto [slots, taken] = slots_for(shadowed);
        for (std::uint32_t slot = 0; slot < slots.size(); ++slot) {
            if (!taken[slot] && slots[slot].light == shadowed.key) {
                taken[slot] = true;
                shadowed.slot = slot;
                break;
            }
        }
    }
    for (ShadowLight& shadowed : m_shadow_lights) {
        if (shadowed.slot.has_value()) {
            continue;
        }
        const auto [slots, taken] = slots_for(shadowed);
        std::optional<std::uint32_t> chosen;
        for (std::uint32_t slot = 0; slot < slots.size(); ++slot) {
            if (!taken[slot] && (!chosen.has_value() || !slots[slot].light.has_value())) {
                chosen = slot;
                if (!slots[slot].light.has_value()) {
                    break;
                }
            }
        }
        // There are as many slots as lights may take them.
        DREAM_ASSERT(chosen.has_value(), "A shadowed light found no slot of the shadow map");
        taken[*chosen] = true;
        shadowed.slot = chosen;
        slots[*chosen] = LightSlot{.light = shadowed.key, .squares = {}};
    }

    m_ray_lamps.clear();
    for (const ShadowLight& shadowed : m_shadow_lights) {
        const Light& light = frame.lights[m_light_order[shadowed.order].second];
        const auto first_view = static_cast<std::uint32_t>(m_shadow_views.size());
        const std::size_t at =
            k_light_header_texels + std::size_t{shadowed.order} * k_texels_per_light;
        const std::uint32_t slot = *shadowed.slot;
        if (light.type == LightType::Spot) {
            const LightView seen = spot_view(light, atlas.spot_size);
            const rhi::ScissorRect square = atlas.spot(slot);
            add_view(seen, square, m_spot_slots[slot].squares[0]);
            m_light_data[at + 3].y = 1.0f;
            m_light_data[at + 3].z = seen.normal_offset;
            m_light_data[at + 4] = Vec4{static_cast<float>(square.x), static_cast<float>(square.y),
                                        static_cast<float>(square.width), seen.focal};
        } else {
            for (std::uint32_t face = 0; face < k_point_faces; ++face) {
                const LightView seen = point_face_view(light, face, atlas.point_size);
                add_view(seen, atlas.point_face(slot, face), m_point_slots[slot].squares[face]);
                if (face == 0) {
                    // The shader finds each face's square from the first's number, as
                    // ShadowAtlas::point_face does.
                    m_light_data[at + 3].y = 1.0f;
                    m_light_data[at + 3].z = seen.normal_offset;
                    m_light_data[at + 4] =
                        Vec4{static_cast<float>(slot * k_point_faces),
                             static_cast<float>(atlas.cascades_height() + atlas.spots_height()),
                             static_cast<float>(atlas.point_size), seen.focal};
                }
            }
        }
        if (m_rays_in_frame && m_ray_lamps.size() < k_ray_lamps) {
            m_ray_lamps.push_back(
                RayLamp{.position_range = m_light_data[at],
                        .direction_outer = light.type == LightType::Spot ? m_light_data[at + 2]
                                                                         : Vec4{0, 0, 0, -2.0f},
                        .square = m_light_data[at + 4],
                        .normal_offset = m_light_data[at + 3].z,
                        .first_view = first_view,
                        .views = static_cast<std::uint32_t>(m_shadow_views.size()) - first_view});
            // By which the lit shaders tell them, and which is which.
            m_light_data[at + 3].y = 1.0f + static_cast<float>(m_ray_lamps.size());
        }
    }
    for (std::uint32_t cluster = 0; cluster < cluster_count; ++cluster) {
        Vec4& entry = m_light_data[cluster_start + cluster / 2];
        const auto start = static_cast<float>(m_cluster_starts[cluster]);
        const auto lights = static_cast<float>(m_cluster_counts[cluster]);
        if (cluster % 2 == 0) {
            entry.x = start;
            entry.y = lights;
        } else {
            entry.z = start;
            entry.w = lights;
        }
    }
    // The lists, filled in the order the counts were made, so each stays within its count.
    std::vector<std::uint32_t>& filled = m_cluster_counts;
    std::vector<std::uint32_t>& limits = m_cluster_limits;
    limits.assign(filled.begin(), filled.end());
    std::ranges::fill(filled, 0);
    for (const LightReach& reach : m_light_reach) {
        for (std::uint32_t z = reach.low[2]; z <= reach.high[2]; ++z) {
            for (std::uint32_t y = reach.low[1]; y <= reach.high[1]; ++y) {
                for (std::uint32_t x = reach.low[0]; x <= reach.high[0]; ++x) {
                    const std::uint32_t cluster = cluster_of(x, y, z);
                    if (filled[cluster] >= limits[cluster]) {
                        continue;
                    }
                    const std::uint32_t slot = m_cluster_starts[cluster] + filled[cluster]++;
                    Vec4& packed = m_light_data[index_start + slot / 4];
                    const auto value = static_cast<float>(reach.light);
                    switch (slot % 4) {
                    case 0:
                        packed.x = value;
                        break;
                    case 1:
                        packed.y = value;
                        break;
                    case 2:
                        packed.z = value;
                        break;
                    default:
                        packed.w = value;
                        break;
                    }
                }
            }
        }
    }
    const std::uint32_t texels_used = index_start + (total + 3) / 4;
    m_light_rows_used = (texels_used + k_light_texture_width - 1) / k_light_texture_width;
    return count > 0;
}

void ForwardRenderer::prepare_joints(std::span<const MeshDraw> meshes) {
    m_joint_start.assign(meshes.size(), -1.0f);
    m_pose_start.clear();
    m_joint_rows_used = 0;
    if (!m_light_texture.exists()) {
        return;
    }
    const std::uint32_t room = m_settings.max_skinned_joints * k_texels_per_joint;
    std::uint32_t used = 0;
    bool full = false;
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        const std::span<const Mat4> pose = meshes[index].joint_matrices;
        if (pose.empty()) {
            continue;
        }
        // The parts of one character share their skin's matrices, so they share their texels.
        auto placed = m_pose_start.find(pose.data());
        if (placed == m_pose_start.end()) {
            const auto joints = static_cast<std::uint32_t>(std::min(pose.size(), k_max_joints));
            if (used + joints * k_texels_per_joint > room) {
                full = true;
                continue;
            }
            // Each joint as three rows of a 3x4 matrix, as skinning.slang reads them.
            Vec4* const rows = m_light_data.data() + k_first_joint_texel + used;
            for (std::uint32_t joint = 0; joint < joints; ++joint) {
                const Mat4& matrix = pose[joint];
                for (std::uint32_t row = 0; row < 3; ++row) {
                    const auto element = [&](std::size_t column) {
                        const Vec4& values = matrix.columns[column];
                        return row == 0 ? values.x : row == 1 ? values.y : values.z;
                    };
                    rows[joint * 3 + row] = Vec4{element(0), element(1), element(2), element(3)};
                }
            }
            placed = m_pose_start.emplace(pose.data(), used).first;
            used += joints * k_texels_per_joint;
        }
        // The texel the part's joints start at rides in its first model column's w, otherwise 0.
        const float start = static_cast<float>(k_first_joint_texel + placed->second);
        m_joint_start[index] = start;
        m_instances[index].model[0].w = start;
    }
    m_joint_rows_used = (used + k_light_texture_width - 1) / k_light_texture_width;
    if (full && !m_warned_joints) {
        DREAM_LOG_WARNING("The frame's skinned parts have more than {} joints in all, so some "
                          "aren't drawn; raise renderer.max_skinned_joints",
                          m_settings.max_skinned_joints);
        m_warned_joints = true;
    }
}

core::Result<MaterialShaderInfo>
ForwardRenderer::load_material_shader(std::string_view name, const FileReader& read_file) {
    auto made = std::make_unique<MaterialShader>();
    made->name = std::string(name);
    const std::string_view suffix = m_device->shader_file_suffix();
    const auto parameters =
        read_file(material_shader_file(name, std::format("parameters{}.toml", suffix)));
    if (!parameters.has_value()) {
        return parameters.error();
    }
    core::Result<MaterialShaderInfo> info = parse_material_parameters(std::string_view(
        reinterpret_cast<const char*>(parameters.value().data()), parameters.value().size()));
    if (!info.has_value()) {
        return info.error();
    }
    made->info = std::move(info).value();
    for (std::size_t stage = 0; stage < k_material_stages; ++stage) {
        auto code = read_file(
            material_shader_file(name, std::format("{}{}", material_stage_file(stage), suffix)));
        if (!code.has_value()) {
            return code.error();
        }
        made->code[stage] = std::move(code).value();
    }

    const auto known = std::ranges::find_if(
        m_material_shaders,
        [&](const std::unique_ptr<MaterialShader>& shader) { return shader->name == name; });
    made->info.id = static_cast<MaterialShaderId>(known - m_material_shaders.begin() + 1);
    if (known == m_material_shaders.end()) {
        m_material_shaders.push_back(std::move(made));
        return m_material_shaders.back()->info;
    }
    // Loaded again: everything the old one draws with is made first, so one that can't be leaves
    // the old one drawing. Between frames, so nothing still draws with it.
    for (const MaterialShader::Made& old : (*known)->pipelines) {
        if (old.pipeline.exists()) {
            if (const auto again = make_material_pipeline(*made, old.variant); !again.has_value()) {
                return again.error();
            }
        }
    }
    *known = std::move(made);
    return (*known)->info;
}

core::Result<void> ForwardRenderer::prepare_material_shader(MaterialShaderId id,
                                                            const MaterialShaderUse& use) {
    MaterialShader* const shader = material_shader(id);
    if (shader == nullptr) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("There is no material shader {}", id)};
    }
    MaterialVariant variant{
        .alpha_mode = use.alpha_mode, .skinned = use.skinned, .double_sided = use.double_sided};
    const bool lights_cast = m_project.spot_shadows > 0 || m_project.point_shadows > 0;
    for (const bool light_shadows : {false, true}) {
        // With fog too, once a frame had any (ADR 0146).
        for (const bool fog : {false, true}) {
            if ((light_shadows && !lights_cast) || (fog && !m_fog_used)) {
                continue;
            }
            variant.light_shadows = light_shadows;
            variant.fog = fog;
            if (const auto made = make_material_pipeline(*shader, variant); !made.has_value()) {
                return made.error();
            }
        }
    }
    if (m_prepass && use.alpha_mode != AlphaMode::Blend) {
        if (const auto made =
                make_material_pipeline(*shader, MaterialVariant{.alpha_mode = use.alpha_mode,
                                                                .skinned = use.skinned,
                                                                .double_sided = use.double_sided,
                                                                .prepass = true});
            !made.has_value()) {
            return made.error();
        }
    }
    const bool casts =
        use.alpha_mode == AlphaMode::Mask || (use.moves && use.alpha_mode == AlphaMode::Opaque);
    if (casts && m_project.shadow_resolution > 0) {
        if (const auto made =
                make_material_pipeline(*shader, MaterialVariant{.shadow = true,
                                                                .alpha_mode = use.alpha_mode,
                                                                .skinned = use.skinned});
            !made.has_value()) {
            return made.error();
        }
    }
    return {};
}

// The stages one way of drawing a material shader uses. An opaque caster has no fragment shader.
std::pair<MaterialStage, std::optional<MaterialStage>> stages_of(const MaterialVariant& variant) {
    const bool masked = variant.alpha_mode == AlphaMode::Mask;
    if (variant.shadow) {
        return {variant.skinned ? MaterialStage::SkinnedShadowVertex : MaterialStage::ShadowVertex,
                masked ? std::optional(MaterialStage::MaskedShadowFragment) : std::nullopt};
    }
    if (variant.prepass) {
        const MaterialStage vertex =
            masked ? (variant.skinned ? MaterialStage::MaskedSkinnedPrepassVertex
                                      : MaterialStage::MaskedPrepassVertex)
                   : (variant.skinned ? MaterialStage::SkinnedPrepassVertex
                                      : MaterialStage::PrepassVertex);
        return {vertex,
                masked ? MaterialStage::MaskedPrepassFragment : MaterialStage::PrepassFragment};
    }
    MaterialStage fragment = masked ? MaterialStage::MaskedFragment : MaterialStage::Fragment;
    if (variant.fog && variant.light_shadows) {
        fragment = masked ? MaterialStage::MaskedFogLightShadowsFragment
                          : MaterialStage::FogLightShadowsFragment;
    } else if (variant.fog) {
        fragment = masked ? MaterialStage::MaskedFogFragment : MaterialStage::FogFragment;
    } else if (variant.light_shadows) {
        fragment = masked ? MaterialStage::MaskedLightShadowsFragment
                          : MaterialStage::LightShadowsFragment;
    }
    return {variant.skinned ? MaterialStage::SkinnedVertex : MaterialStage::Vertex, fragment};
}

// The same state as the standard surface's pipelines, in make_scene_pipelines.
rhi::PipelineDesc ForwardRenderer::material_desc(const MaterialShader& shader,
                                                 const MaterialVariant& variant) const {
    const auto [vertex, fragment] = stages_of(variant);
    rhi::PipelineDesc desc{
        .vertex_shader = shader.shaders[static_cast<std::size_t>(vertex)].get(),
        .fragment_shader = fragment.has_value()
                               ? shader.shaders[static_cast<std::size_t>(*fragment)].get()
                               : rhi::ShaderHandle{},
        .vertex_stride = sizeof(MeshVertex),
        .attributes = variant.skinned ? std::span<const rhi::VertexAttribute>(k_skinned_attributes)
                                      : std::span<const rhi::VertexAttribute>(k_colored_attributes),
        .instance_stride = sizeof(InstanceData),
        .instance_attributes = k_instance_attributes,
    };
    if (variant.shadow) {
        desc.cull = rhi::CullMode::None;
        desc.depth_bias = 1.0f;
        desc.slope_depth_bias = 1.5f;
        desc.depth_target = k_depth_format;
        return desc;
    }
    desc.depth_bias = variant.prepass ? 0.0f : k_lit_depth_bias;
    const bool blended = variant.alpha_mode == AlphaMode::Blend;
    desc.blend = blended ? rhi::BlendMode::PremultipliedAlpha : rhi::BlendMode::Opaque;
    desc.depth_write = !blended;
    if (variant.double_sided) {
        desc.cull = rhi::CullMode::None;
    }
    desc.color_target = variant.prepass ? std::optional(k_motion_format) : m_project.hdr_format;
    desc.depth_target =
        m_project.hdr_format.has_value() ? std::optional(k_depth_format) : std::nullopt;
    return desc;
}

core::Result<void> ForwardRenderer::make_filtered(const MaterialShader& shader,
                                                  MaterialShader::Made& made) {
    rhi::PipelineDesc desc = material_desc(shader, made.variant);
    desc.color_target = k_filter_format;
    desc.depth_target = k_depth_format;
    const core::Result<rhi::PipelineHandle> created = m_device->create_pipeline(desc);
    if (!created.has_value()) {
        return created.error();
    }
    made.filtered = OwnedPipeline(*m_device, created.value());
    return {};
}

core::Result<rhi::PipelineHandle>
ForwardRenderer::make_material_pipeline(MaterialShader& shader, const MaterialVariant& variant) {
    MaterialShader::Made& made = shader.pipelines[variant.index()];
    if (made.pipeline.exists()) {
        return made.pipeline.get();
    }
    const auto [vertex, fragment] = stages_of(variant);
    for (const std::optional<MaterialStage> stage : {std::optional(vertex), fragment}) {
        if (!stage.has_value()) {
            continue;
        }
        OwnedShader& compiled = shader.shaders[static_cast<std::size_t>(*stage)];
        if (!compiled.exists()) {
            const auto created = m_device->create_shader(
                is_vertex(*stage) ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment,
                shader.code[static_cast<std::size_t>(*stage)]);
            if (!created.has_value()) {
                return created.error();
            }
            compiled = OwnedShader(*m_device, created.value());
        }
    }
    const core::Result<rhi::PipelineHandle> created =
        m_device->create_pipeline(material_desc(shader, variant));
    if (!created.has_value()) {
        return created.error();
    }
    made.variant = variant;
    made.pipeline = OwnedPipeline(*m_device, created.value());
    return made.pipeline.get();
}

rhi::PipelineHandle ForwardRenderer::material_pipeline(MaterialShader& shader,
                                                       const MaterialVariant& variant) {
    MaterialShader::Made& made = shader.pipelines[variant.index()];
    if (made.failed) {
        return {};
    }
    const auto failed = [&](const core::Error& error) {
        DREAM_LOG_WARNING(
            "The material shader '{}' can't be drawn, so its materials look standard: "
            "{}",
            shader.name, error.message);
        made.failed = true;
        return rhi::PipelineHandle{};
    };
    const core::Result<rhi::PipelineHandle> pipeline = make_material_pipeline(shader, variant);
    if (!pipeline.has_value()) {
        return failed(pipeline.error());
    }
    // With a color filter and no HDR, the scene is drawn into the filter's target.
    if (m_filtering && !variant.shadow && !m_project.hdr_format.has_value()) {
        if (!made.filtered.exists()) {
            if (const core::Result<void> twin = make_filtered(shader, made); !twin.has_value()) {
                return failed(twin.error());
            }
        }
        return made.filtered.get();
    }
    return pipeline.value();
}

bool ForwardRenderer::send_material_block(rhi::CommandList& commands, const MaterialShader& shader,
                                          std::span<const std::byte> parameters) {
    // MaterialBlock in dream/material.slang: the time and wind, then the parameters. Whole vec4s,
    // as blocks are, with zeros for parameters the caller didn't give.
    const std::size_t size = (sizeof(Vec4) + shader.info.size + 15) / 16 * 16;
    const std::size_t room = (size + k_material_block_alignment - 1) / k_material_block_alignment *
                             k_material_block_alignment;
    if (m_material_bytes_used + room > k_material_bytes_per_frame) {
        if (!m_warned_material_bytes) {
            DREAM_LOG_WARNING("The frame has too many draws with their own material parameters, so "
                              "some aren't drawn; use entity_values for what differs between many "
                              "entities");
            m_warned_material_bytes = true;
        }
        return false;
    }
    m_material_bytes_used += room;
    m_material_block.assign(size, std::byte{0});
    std::memcpy(m_material_block.data(), &m_material_clock, sizeof(m_material_clock));
    const std::size_t given = std::min<std::size_t>(parameters.size(), shader.info.size);
    if (given > 0) {
        std::memcpy(m_material_block.data() + sizeof(m_material_clock), parameters.data(), given);
    }
    commands.set_draw_uniforms(m_material_block);
    return true;
}

bool ForwardRenderer::bind_part(rhi::CommandList& commands, const MeshDraw& mesh, Pass pass,
                                Bound& bound, bool clusters) {
    const bool casters = is_shadow(pass);
    const bool shaded = uses_shader(mesh, pass);
    rhi::PipelineHandle wanted;
    if (shaded) {
        MaterialShader& shader = *material_shader(mesh.shader);
        wanted = material_pipeline(
            shader, MaterialVariant{.shadow = casters,
                                    .alpha_mode = mesh.material.alpha_mode,
                                    .skinned = !mesh.joint_matrices.empty(),
                                    .double_sided = !casters && mesh.material.double_sided,
                                    .light_shadows =
                                        !casters && !is_prepass(pass) && m_light_shadows_in_frame,
                                    .fog = !casters && !is_prepass(pass) && m_fog_in_frame,
                                    .prepass = is_prepass(pass)});
        // Its time and parameters, when they aren't those of the draw before.
        if (wanted.is_valid() &&
            (bound.shader != mesh.shader || bound.parameters != mesh.shader_parameters.data())) {
            if (!send_material_block(commands, shader, mesh.shader_parameters)) {
                return false;
            }
            bound.shader = mesh.shader;
            bound.parameters = mesh.shader_parameters.data();
        }
    }
    if (!wanted.is_valid()) {
        // The standard surface's: skinned or not, and for lit passes, one- or double-sided.
        const bool skinned = !mesh.joint_matrices.empty();
        const Pipelines& made = *m_pipelines;
        switch (pass) {
        case Pass::Shadow:
            wanted = (skinned ? made.shadow_skinned : made.shadow).get();
            break;
        case Pass::ShadowMasked:
            wanted = (skinned ? made.shadow_masked_skinned : made.shadow_masked).get();
            break;
        case Pass::Prepass:
        case Pass::PrepassMasked:
            wanted = lit_pipeline(made.prepass, mesh, clusters);
            break;
        case Pass::Opaque:
        case Pass::Masked:
        case Pass::Blend:
            wanted = lit_pipeline(m_light_shadows_in_frame && made.lit_light_shadows.has_value()
                                      ? *made.lit_light_shadows
                                      : made.lit,
                                  mesh, clusters);
            break;
        }
    }
    if (wanted != bound.pipeline) {
        bind(commands, wanted);
        bound.pipeline = wanted;
    }
    if (clusters) {
        if (mesh.clusters.buffer != bound.clusters) {
            commands.bind_storage_buffer(0, mesh.clusters.buffer);
            commands.bind_storage_buffer(1, mesh.vertices);
            bound.clusters = mesh.clusters.buffer;
        }
    } else if (mesh.vertices != bound.vertices) {
        commands.bind_vertex_buffer(mesh.vertices);
        bound.vertices = mesh.vertices;
    }
    if (!clusters && mesh.indices != bound.indices) {
        commands.bind_index_buffer(mesh.indices, rhi::IndexFormat::UInt32);
        bound.indices = mesh.indices;
    }
    if ((pass == Pass::ShadowMasked || pass == Pass::PrepassMasked) && !shaded) {
        commands.bind_texture(mesh.material.base_color_texture);
    } else if (pass != Pass::Shadow && pass != Pass::Prepass) {
        const MeshMaterial& material = mesh.material;
        commands.bind_texture(material.base_color_texture);
        // Without a normal map, a flat one, which leaves the surface's normal as it is.
        commands.bind_texture(k_normal_slot, material.normal_texture.is_valid()
                                                 ? material.normal_texture
                                                 : m_flat_normal.get());
        commands.bind_texture(k_metallic_roughness_slot, material.metallic_roughness_texture);
        commands.bind_texture(k_occlusion_slot, material.occlusion_texture);
        commands.bind_texture(k_emissive_slot, material.emissive_texture);
    }
    return true;
}

bool ForwardRenderer::make_crowd_room(std::uint32_t instances, std::uint32_t first_pass) {
    const auto make = [&](std::size_t bytes) -> OwnedBuffer {
        const core::Result<rhi::BufferHandle> buffer = m_device->create_buffer(
            rhi::BufferUsage::Storage, std::vector<std::byte>(bytes, std::byte{0}));
        if (!buffer.has_value()) {
            DREAM_LOG_ERROR("Crowds aren't drawn, as there is no memory to choose their copies in: "
                            "{}",
                            buffer.error().message);
            m_crowds_failed = true;
            return {};
        }
        return OwnedBuffer(*m_device, buffer.value());
    };
    if (!m_crowd_draw_buffer.exists()) {
        m_crowd_draw_buffer =
            make(std::size_t{k_most_crowd_draws} * 2 * rhi::k_storage_element_size);
    }
    // Room to spare, so that it is made again a few times and not in every frame.
    const auto grow = [&](OwnedBuffer& buffer, std::uint32_t& room, std::uint32_t wanted) {
        if (buffer.exists() && room >= wanted) {
            return;
        }
        room = std::min(std::bit_ceil(std::max(wanted, 1024u)), k_most_crowd_instances);
        buffer.reset();
        buffer = make(std::size_t{room} * sizeof(InstanceData));
    };
    grow(m_crowd_instances, m_crowd_room, instances);
    grow(m_crowd_first_pass, m_crowd_first_pass_room, std::max(first_pass, 1u));
    return !m_crowds_failed;
}

void ForwardRenderer::prepare_crowds(rhi::CommandList& commands, const Frame& frame,
                                     std::span<const core::Frustum> cascades, bool every_light,
                                     bool first_pass, FrameStats& stats) {
    m_crowd_draws.clear();
    m_crowd_runs.clear();
    if (frame.crowds.empty() || !draws_crowds() || m_crowds_failed) {
        return;
    }
    DREAM_PROFILE_ZONE("Choose the copies of crowds");
    // As in prepare_meshes: how many pixels a meter is at a meter from the camera.
    const Mat4& matrix = frame.view->view_projection;
    const Vec3 row{matrix.columns[0].y, matrix.columns[1].y, matrix.columns[2].y};
    const float pixels_per_unit = core::length(row) * static_cast<float>(frame.size.height) * 0.5f;
    const Vec3 eye = frame.view->eye;
    std::uint32_t instances = 0;

    const auto choose = [&](const core::Frustum& seen, std::uint32_t view) {
        for (std::uint32_t index = 0; index < frame.crowds.size(); ++index) {
            const Crowd& crowd = frame.crowds[index];
            const MeshDraw& mesh = crowd.mesh;
            const bool camera = view == 0;
            const float full_reach = crowd.reach * m_settings.crowd_reach_scale;
            const float reach =
                camera ? full_reach
                       : std::min(crowd.shadow_reach * m_settings.crowd_reach_scale, full_reach);
            if (mesh.material.alpha_mode == AlphaMode::Blend || (!camera && !mesh.casts_shadows) ||
                !crowd.copies.is_valid() || !(reach > 0.0f)) {
                continue;
            }
            const Vec3 middle = (mesh.bounds.min + mesh.bounds.max) * 0.5f;
            const float radius = core::length(mesh.bounds.max - mesh.bounds.min) * 0.5f;

            // The versions, each from how many of the model's sizes away.
            std::array<MeshLod, k_crowd_versions> versions{
                MeshLod{.first_index = mesh.first_index, .index_count = mesh.index_count}};
            std::array<float, k_crowd_versions> from{};
            std::size_t version_count = 1;
            if (m_settings.lod_error > 0.0f) {
                for (const MeshLod& lod : mesh.lods) {
                    if (version_count == k_crowd_versions) {
                        // The simplest, in place of the last.
                        --version_count;
                    }
                    from[version_count] =
                        std::max(lod.error * pixels_per_unit / m_settings.lod_error,
                                 from[version_count - 1]);
                    versions[version_count] = lod;
                    ++version_count;
                }
            }

            CrowdUniforms run{
                .planes = seen.planes,
                .eye = extend(eye, reach),
                .ball = extend(middle, radius),
                // Its reach for shadows ends as sharply as the shadows of far cascades do.
                .simpler_from =
                    Vec4{from[1], from[2], from[3],
                         camera || reach == full_reach ? reach * std::clamp(crowd.fade, 0.0f, 1.0f)
                                                       : 0.0f},
                .base_color = mesh.material.base_color,
                .material = Vec4{mesh.material.metallic, mesh.material.roughness,
                                 mesh.material.normal_scale, mesh.material.occlusion_strength},
                .emissive = extend(mesh.material.emissive, material_features(mesh.material)),
                .values = mesh.shader != 0
                              ? Vec4{mesh.entity_values.x, mesh.entity_values.y,
                                     mesh.more_entity_values.x, mesh.more_entity_values.y}
                              : Vec4{},
                .more = Vec4{mesh.material.alpha_cutoff,
                             mesh.takes_decals ? mesh.material.base_color.w
                                               : -1.0f - mesh.material.base_color.w,
                             0.0f, 0.0f},
            };

            // The cells in view, and how many copies each version may get from them.
            const std::size_t first_run = m_crowd_runs.size();
            std::array<std::uint32_t, k_crowd_versions> rooms{};
            std::uint32_t copies = 0;
            std::uint32_t in_run = 0;
            std::size_t cells = 0;
            const auto end_run = [&] {
                if (in_run > 0) {
                    run.run[3] = in_run;
                    m_crowd_runs.push_back(run);
                }
                run.cells = {};
                in_run = 0;
                cells = 0;
            };
            for (const CrowdCell& cell : crowd.cells) {
                if (cell.count == 0 || !core::intersects(seen, cell.bounds)) {
                    continue;
                }
                const float nearest = distance_to(cell.bounds, eye);
                if (nearest >= reach) {
                    continue;
                }
                const Vec3 corner{std::max(std::abs(cell.bounds.min.x - eye.x),
                                           std::abs(cell.bounds.max.x - eye.x)),
                                  std::max(std::abs(cell.bounds.min.y - eye.y),
                                           std::abs(cell.bounds.max.y - eye.y)),
                                  std::max(std::abs(cell.bounds.min.z - eye.z),
                                           std::abs(cell.bounds.max.z - eye.z))};
                // A little more each way than the shader's sums could differ by.
                const float low =
                    nearest / std::max(cell.largest_scale, 1e-6f) * 0.999f - radius - 0.01f;
                const float high =
                    core::length(corner) / std::max(cell.smallest_scale, 1e-6f) * 1.001f - radius +
                    0.01f;
                for (std::size_t version = 0; version < version_count; ++version) {
                    const bool last = version + 1 == version_count;
                    if (high >= from[version] && (last || low < from[version + 1])) {
                        rooms[version] += cell.count;
                    }
                }
                copies += cell.count;
                // Cells whose copies follow on are one.
                if (cells > 0 && run.cells[cells - 1][0] + run.cells[cells - 1][1] == cell.first) {
                    run.cells[cells - 1][1] += cell.count;
                } else {
                    if (cells == k_crowd_cells_per_run) {
                        end_run();
                    }
                    run.cells[cells++] = {cell.first, cell.count};
                }
                in_run += cell.count;
            }
            end_run();
            if (copies == 0) {
                continue;
            }
            // No version is ever drawn before the full one's place is given, however far away.
            std::uint32_t wanted = 0;
            for (const std::uint32_t room : rooms) {
                wanted += room;
            }
            if (instances + wanted > k_most_crowd_instances ||
                m_crowd_draws.size() + version_count > k_most_crowd_draws) {
                m_crowd_runs.resize(first_run);
                stats.crowd_dropped += copies;
                if (!m_warned_crowds) {
                    DREAM_LOG_WARNING(
                        "A frame has more copies of plants and such than fit, so some "
                        "aren't drawn; give them a shorter reach or more space");
                    m_warned_crowds = true;
                }
                continue;
            }
            (camera ? stats.crowd_copies : stats.crowd_shadows) += copies;
            const auto first_draw = static_cast<std::uint32_t>(m_crowd_draws.size());
            std::array<std::uint32_t, k_crowd_versions> firsts{};
            for (std::size_t version = 0; version < version_count; ++version) {
                firsts[version] = instances;
                m_crowd_draws.push_back(CrowdDraw{.crowd = index,
                                                  .view = view,
                                                  .first_instance = instances,
                                                  .room = rooms[version],
                                                  .first_index = versions[version].first_index,
                                                  .index_count = versions[version].index_count});
                instances += rooms[version];
            }
            for (std::size_t at = first_run; at < m_crowd_runs.size(); ++at) {
                m_crowd_runs[at].firsts = firsts;
                m_crowd_runs[at].rooms = rooms;
                m_crowd_runs[at].run[0] = first_draw;
                m_crowd_runs[at].run[1] = static_cast<std::uint32_t>(version_count);
                m_crowd_runs[at].run[2] = camera && first_pass ? 1 : 0;
            }
        }
    };
    choose(core::frustum_from(matrix), 0);
    const std::uint32_t seen_by_camera = instances;
    for (std::size_t cascade = 0; cascade < cascades.size(); ++cascade) {
        choose(cascades[cascade], static_cast<std::uint32_t>(1 + cascade));
    }
    for (std::size_t light = 0; light < m_shadow_views.size(); ++light) {
        if (every_light || m_shadow_views[light].redraw) {
            choose(core::frustum_from(m_shadow_views[light].view_projection),
                   static_cast<std::uint32_t>(1 + k_max_cascades + light));
        }
    }
    if (m_crowd_draws.empty() || !make_crowd_room(instances, first_pass ? seen_by_camera : 0)) {
        m_crowd_draws.clear();
        return;
    }

    commands.bind_storage_buffer(1, m_crowd_draw_buffer.get());
    commands.bind_storage_buffer(2, m_crowd_instances.get());
    commands.bind_storage_buffer(3, m_crowd_first_pass.get());
    commands.bind_storage_buffer(0, frame.crowds[m_crowd_draws.front().crowd].copies);
    for (std::size_t first = 0; first < m_crowd_draws.size(); first += k_crowd_draws_per_run) {
        CrowdDrawUniforms uniforms;
        const std::size_t count = std::min(k_crowd_draws_per_run, m_crowd_draws.size() - first);
        for (std::size_t at = 0; at < count; ++at) {
            const CrowdDraw& draw = m_crowd_draws[first + at];
            uniforms.draws[at] = {static_cast<std::uint32_t>(first + at), draw.index_count,
                                  draw.first_index, 0};
        }
        uniforms.count[0] = static_cast<std::uint32_t>(count);
        commands.set_uniforms(std::as_bytes(std::span(&uniforms, 1)));
        commands.dispatch(m_pipelines->crowd_draws.get(), {1, 1, 1});
    }
    rhi::BufferHandle bound;
    for (const CrowdUniforms& run : m_crowd_runs) {
        const rhi::BufferHandle copies = frame.crowds[m_crowd_draws[run.run[0]].crowd].copies;
        if (copies != bound) {
            commands.bind_storage_buffer(0, copies);
            bound = copies;
        }
        commands.set_uniforms(std::as_bytes(std::span(&run, 1)));
        commands.dispatch(m_pipelines->crowd.get(), {(run.run[3] + 63) / 64, 1, 1});
    }
    for (std::uint32_t slot = 0; slot < rhi::k_storage_slots; ++slot) {
        commands.bind_storage_buffer(slot, {});
    }
}

void ForwardRenderer::draw_crowds(rhi::CommandList& commands, const Frame& frame, Pass pass,
                                  std::uint32_t view, FrameStats& stats) {
    Bound bound;
    for (std::size_t index = 0; index < m_crowd_draws.size(); ++index) {
        const CrowdDraw& draw = m_crowd_draws[index];
        const MeshDraw& mesh = frame.crowds[draw.crowd].mesh;
        if (draw.view != view || draw.room == 0 || !in_pass(mesh, pass) ||
            !bind_part(commands, mesh, pass, bound)) {
            continue;
        }
        commands.bind_instance_buffer(is_prepass(pass) ? m_crowd_first_pass.get()
                                                       : m_crowd_instances.get(),
                                      std::uint64_t{draw.first_instance} * sizeof(InstanceData));
        commands.draw_indexed_indirect(m_crowd_draw_buffer.get(),
                                       std::uint64_t{index} * 2 * rhi::k_storage_element_size);
        ++stats.draw_calls;
    }
}

void ForwardRenderer::draw_meshes(rhi::CommandList& commands, std::span<const MeshDraw> meshes,
                                  Pass pass, const core::Frustum* view, FrameStats& stats,
                                  bool leftovers) {
    const bool casters = is_shadow(pass);
    m_order.clear();
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        if (!in_pass(meshes[index], pass) || (leftovers && m_hit_by_rays[index] != 0)) {
            continue;
        }
        if (!casters && !meshes[index].in_sight) {
            ++stats.culled;
            continue;
        }
        // A skinned part whose joints found no room is left out.
        if (!meshes[index].joint_matrices.empty() && m_joint_start[index] < 0.0f) {
            continue;
        }
        if (view != nullptr && !core::intersects(*view, m_world_bounds[index])) {
            ++(casters ? stats.shadow_culled : stats.culled);
            continue;
        }
        m_order.push_back(static_cast<std::uint32_t>(index));
    }
    if (m_order.empty()) {
        return;
    }

    // Parts that draw the same indices with the same textures and sides become one draw, whatever
    // their material's factors. Opaque shadows ignore textures; cut-out ones need the base color.
    // Parts drawn with a game's shader also share its parameters, by where they are in memory, and
    // the shader may read every texture.
    const auto key = [&](std::uint32_t index) {
        const MeshDraw& mesh = meshes[index];
        const Chosen& chosen = m_chosen[index];
        const MeshMaterial& material = mesh.material;
        const bool shaded = uses_shader(mesh, pass);
        // The passes that draw no light read textures only to cut holes.
        const bool plain = pass == Pass::Shadow || pass == Pass::Prepass;
        const auto texture = [&](rhi::TextureHandle handle) {
            return (casters || is_prepass(pass)) && (!shaded || plain) ? rhi::TextureHandle{}
                                                                       : handle;
        };
        // Skinned parts each read their own joints, so they share draws too, but not with parts
        // that aren't skinned, whose pipelines differ.
        const bool skinned = !mesh.joint_matrices.empty();
        return std::make_tuple(
            !casters && material.double_sided, skinned, shaded ? mesh.shader : 0,
            shaded ? reinterpret_cast<std::uintptr_t>(mesh.shader_parameters.data()) : 0,
            mesh.vertices, mesh.indices, chosen.first_index, chosen.index_count,
            plain ? rhi::TextureHandle{} : material.base_color_texture,
            texture(material.normal_texture), texture(material.metallic_roughness_texture),
            texture(material.occlusion_texture), texture(material.emissive_texture));
    };
    if (pass == Pass::Blend) {
        // Farthest first, by the middle of each part's box, so nearer glass blends over farther.
        // Equal neighbours still share a draw.
        m_distances.resize(meshes.size());
        const Vec3 eye = m_eye;
        for (const std::uint32_t index : m_order) {
            const MeshDraw& mesh = meshes[index];
            const Vec3 middle = mesh.bounds.empty()
                                    ? Vec3{}
                                    : (mesh.bounds.min + mesh.bounds.max) * 0.5f;
            const Vec3 world = core::transform_point(mesh.model, middle);
            m_distances[index] = core::length_squared(world - eye);
        }
        std::ranges::stable_sort(m_order, [&](std::uint32_t a, std::uint32_t b) {
            return m_distances[a] > m_distances[b];
        });
    } else {
        std::ranges::stable_sort(m_order,
                                 [&](std::uint32_t a, std::uint32_t b) { return key(a) < key(b); });
    }

    Bound bound;
    for (std::size_t first = 0; first < m_order.size();) {
        std::size_t last = first + 1;
        while (last < m_order.size() && last - first < k_max_instances_per_draw &&
               key(m_order[last]) == key(m_order[first])) {
            ++last;
        }
        const MeshDraw& mesh = meshes[m_order[first]];
        const Chosen& chosen = m_chosen[m_order[first]];
        m_batch.clear();
        for (std::size_t at = first; at < last; ++at) {
            m_batch.push_back(is_prepass(pass) ? m_prepass_instances[m_order[at]]
                                               : m_instances[m_order[at]]);
        }
        const auto count = static_cast<std::uint32_t>(last - first);
        first = last;

        if (uses_clusters(mesh, chosen.simplified, pass) &&
            m_cluster_draws + count <= k_max_cluster_draws) {
            m_cluster_draws += count;
            bind_part(commands, mesh, pass, bound, true);
            for (std::uint32_t at = 0; at < count; ++at) {
                if (draw_clusters(commands, meshes[m_order[last - count + at]], m_batch[at])) {
                    ++stats.draw_calls;
                    stats.clusters += mesh.clusters.count;
                }
            }
            stats.draws += count;
            continue;
        }
        if (!bind_part(commands, mesh, pass, bound)) {
            continue;
        }
        if (!mesh.joint_matrices.empty() && !casters) {
            stats.skinned += count;
        }
        if (!commands.bind_instances(std::as_bytes(std::span(m_batch)))) {
            if (!m_warned_instances) {
                DREAM_LOG_WARNING("The frame's vertex memory is used up, so some parts aren't "
                                  "drawn");
                m_warned_instances = true;
            }
            break;
        }
        commands.draw_indexed_instanced(chosen.first_index, chosen.index_count, count);
        ++stats.draw_calls;
        if (casters) {
            stats.shadow_casters += count;
        } else {
            stats.draws += count;
            if (pass == Pass::Blend) {
                stats.blended += count;
            }
            if (chosen.simplified) {
                stats.simplified += count;
            }
        }
    }
    if (bound.clusters.is_valid()) {
        commands.bind_storage_buffer(0, {});
        commands.bind_storage_buffer(1, {});
    }
}

bool ForwardRenderer::draw_clusters(rhi::CommandList& commands, const MeshDraw& mesh,
                                    const InstanceData& instance) {
    const std::optional<Mat4> to_model = core::inverse(mesh.model);
    if (!to_model.has_value()) {
        return false;
    }
    // The shaders leave clusters out in the model's space, whatever its matrix does to it.
    ClusterDraw draw{.instance = instance};
    for (std::size_t index = 0; index < draw.planes.size(); ++index) {
        const Vec4& plane = m_seen.planes[index];
        const auto along = [&](const Vec4& column) {
            return plane.x * column.x + plane.y * column.y + plane.z * column.z;
        };
        const auto& columns = mesh.model.columns;
        const Vec3 normal{along(columns[0]), along(columns[1]), along(columns[2])};
        const float inverse = 1.0f / std::max(core::length(normal), 1e-20f);
        draw.planes[index] = {normal.x * inverse, normal.y * inverse, normal.z * inverse,
                              (along(columns[3]) + plane.w) * inverse};
    }
    const Vec3 eye = core::transform_point(*to_model, m_eye);
    // A mirrored part shows its triangles' other sides.
    const auto& c = mesh.model.columns;
    const bool mirrored =
        core::dot(core::cross(Vec3{c[0].x, c[0].y, c[0].z}, Vec3{c[1].x, c[1].y, c[1].z}),
                  Vec3{c[2].x, c[2].y, c[2].z}) < 0.0f;
    draw.eye = {eye.x, eye.y, eye.z, mesh.material.double_sided || mirrored ? 0.0f : 1.0f};
    draw.counts = {mesh.clusters.first, mesh.clusters.count, mesh.clusters.vertices_at,
                   mesh.clusters.triangles_at};
    commands.set_draw_uniforms(std::as_bytes(std::span(&draw, 1)));
    commands.draw_mesh_tasks((mesh.clusters.count + k_clusters_per_task - 1) / k_clusters_per_task);
    return true;
}

void ForwardRenderer::draw_lines(rhi::CommandList& commands, std::span<const LineVertex> lines,
                                 FrameStats& stats) {
    if (lines.empty()) {
        return;
    }
    bind(commands, m_pipelines->lines.get());
    // Drawn in pieces that fit the frame's vertex memory, until it is used up.
    constexpr std::size_t k_vertices_per_draw = 8192;
    for (std::size_t first = 0; first < lines.size(); first += k_vertices_per_draw) {
        const std::span<const LineVertex> piece =
            lines.subspan(first, std::min(k_vertices_per_draw, lines.size() - first));
        if (!commands.draw_vertices(std::as_bytes(piece), static_cast<std::uint32_t>(piece.size()))) {
            break;
        }
        stats.lines += static_cast<std::uint32_t>(piece.size() / 2);
    }
}

void ForwardRenderer::draw_sprites(rhi::CommandList& commands, const Frame& frame,
                                   FrameStats& stats) {
    // Sprites need the 2D camera; a frame without one draws none.
    if (frame.sprites.empty() || !frame.sprite_view.has_value() ||
        !m_pipelines->sprites.exists()) {
        return;
    }
    DREAM_PROFILE_ZONE("Sprites");
    FrameUniforms camera{};
    camera.view_projection = *frame.sprite_view;
    bind(commands, m_pipelines->sprites.get());
    commands.set_uniforms(std::as_bytes(std::span(&camera, 1)));
    commands.bind_vertex_buffer(m_quad_corners.get());
    commands.bind_index_buffer(m_quad_indices.get(), rhi::IndexFormat::UInt32);
    for (const SpriteBatch& batch : frame.sprites) {
        if (batch.sprites.empty()) {
            continue;
        }
        const SpriteConstants constants{
            .settings = Vec4{batch.filter == SpriteFilter::Pixel ? 1.0f : 0.0f,
                             static_cast<float>(std::max(batch.texture_width, 1u)),
                             static_cast<float>(std::max(batch.texture_height, 1u)), 0.0f}};
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        commands.bind_texture(batch.texture);
        for (std::size_t first = 0; first < batch.sprites.size(); first += k_max_sprites_per_draw) {
            const std::span<const SpriteQuad> piece = batch.sprites.subspan(
                first, std::min(k_max_sprites_per_draw, batch.sprites.size() - first));
            m_sprite_instances.clear();
            for (const SpriteQuad& sprite : piece) {
                m_sprite_instances.push_back(SpriteInstance{
                    .position_size = Vec4{sprite.position.x, sprite.position.y, sprite.size.x,
                                          sprite.size.y},
                    .uv_rect = sprite.uv,
                    .color = sprite.color,
                    .pivot_turn = Vec4{sprite.pivot.x, sprite.pivot.y, std::cos(sprite.rotation),
                                       std::sin(sprite.rotation)}});
            }
            if (!commands.bind_instances(std::as_bytes(std::span(m_sprite_instances)))) {
                return;
            }
            commands.draw_indexed_instanced(0, static_cast<std::uint32_t>(k_particle_indices.size()),
                                            static_cast<std::uint32_t>(piece.size()));
            ++stats.draw_calls;
            stats.sprites += static_cast<std::uint32_t>(piece.size());
        }
    }
    DREAM_PROFILE_VALUE("Sprites", stats.sprites);
}

void ForwardRenderer::draw_trails(rhi::CommandList& commands, const Frame& frame,
                                  FrameStats& stats) {
    if (frame.trails.empty() || !frame.view.has_value() || !m_pipelines->trails.exists()) {
        return;
    }
    DREAM_PROFILE_ZONE("Trails");
    const Vec3 eye = frame.view->eye;
    // Those of particles moved on the GPU first (ADR 0066): one instance a particle, its ribbon
    // built from the module's buffer, a dead particle's or a trail too short with no length.
    if (m_pipelines->trails_gpu.exists()) {
        bool bound = false;
        for (const TrailBatch& batch : frame.trails) {
            if (!batch.gpu_trails.is_valid() || batch.gpu_count == 0 || batch.gpu_points < 2 ||
                batch.gpu_points > k_max_trail_points) {
                continue;
            }
            if (!bound) {
                bind(commands, m_pipelines->trails_gpu.get());
                commands.bind_vertex_buffer(m_trail_ribbon.get());
                commands.bind_index_buffer(m_trail_ribbon_indices.get(), rhi::IndexFormat::UInt32);
                bound = true;
            }
            const bool additive = batch.blend == ParticleBlend::Additive;
            const GpuTrailConstants constants{
                // And the run of slots drawn (ADR 0079).
                .settings = Vec4{batch.texture.is_valid() ? 1.0f : 0.0f, additive ? 1.0f : 0.0f,
                                 static_cast<float>(batch.gpu_first),
                                 static_cast<float>(batch.gpu_slots > 0 ? batch.gpu_slots
                                                                        : batch.gpu_count)},
                .eye_points = extend(eye, static_cast<float>(batch.gpu_points))};
            commands.push_constants(std::as_bytes(std::span(&constants, 1)));
            commands.bind_texture(batch.texture);
            commands.bind_storage_buffer(0, batch.gpu_trails);
            commands.draw_indexed_instanced(0, 6 * batch.gpu_points, batch.gpu_count);
            commands.bind_storage_buffer(0, rhi::BufferHandle{});
            ++stats.draw_calls;
            // Every slot drawn, as with the particles: which have trails is only known on the GPU.
            stats.trails += batch.gpu_count;
        }
    }
    bind(commands, m_pipelines->trails.get());
    for (const TrailBatch& batch : frame.trails) {
        if (batch.gpu_trails.is_valid()) {
            continue;
        }
        // Each trail's ribbon: at every point, its two edges, across the way the trail goes and
        // the way to the camera, so it faces the camera as it turns. Then two triangles a segment.
        m_trail_vertices.clear();
        std::size_t first = 0;
        for (const std::uint32_t length : batch.lengths) {
            if (first + length > batch.points.size()) {
                break;
            }
            const std::span<const TrailPoint> points = batch.points.subspan(first, length);
            first += length;
            if (length < 2) {
                continue;
            }
            ++stats.trails;
            Vec3 last_side{1.0f, 0.0f, 0.0f};
            const auto edges = [&](std::size_t index) {
                const TrailPoint& point = points[index];
                const Vec3 along = points[std::min(index + 1, points.size() - 1)].position -
                                   points[index == 0 ? 0 : index - 1].position;
                Vec3 side = core::cross(along, eye - point.position);
                const float length_of_side = core::length(side);
                // Seen end on, or not moving: the last side, so the ribbon doesn't twist.
                side = length_of_side > 1e-6f ? side / length_of_side : last_side;
                last_side = side;
                const float u = static_cast<float>(index) / static_cast<float>(points.size() - 1);
                const Vec3 half = side * (point.width * 0.5f);
                return std::array{
                    TrailVertex{point.position + half, core::Vec2{u, 0.0f}, point.color},
                    TrailVertex{point.position - half, core::Vec2{u, 1.0f}, point.color}};
            };
            std::array<TrailVertex, 2> tail = edges(0);
            for (std::size_t index = 1; index < points.size(); ++index) {
                const std::array<TrailVertex, 2> head = edges(index);
                for (const TrailVertex& vertex :
                     {tail[0], tail[1], head[0], tail[1], head[1], head[0]}) {
                    m_trail_vertices.push_back(vertex);
                }
                ++stats.trail_segments;
                tail = head;
            }
        }
        if (m_trail_vertices.empty()) {
            continue;
        }
        const bool additive = batch.blend == ParticleBlend::Additive;
        const TrailConstants constants{.settings = Vec4{batch.texture.is_valid() ? 1.0f : 0.0f,
                                                        additive ? 1.0f : 0.0f, 0.0f, 0.0f}};
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        commands.bind_texture(batch.texture);
        for (std::size_t at = 0; at < m_trail_vertices.size(); at += k_trail_vertices_per_draw) {
            const std::span<const TrailVertex> piece = std::span(m_trail_vertices).subspan(
                at, std::min(k_trail_vertices_per_draw, m_trail_vertices.size() - at));
            if (!commands.draw_vertices(std::as_bytes(piece),
                                        static_cast<std::uint32_t>(piece.size()))) {
                break;
            }
        }
    }
}

void ForwardRenderer::draw_particles(rhi::CommandList& commands, const Frame& frame,
                                     FrameStats& stats, bool soft) {
    if (frame.particles.empty() || !frame.view.has_value() || !m_pipelines->particles.exists()) {
        return;
    }
    DREAM_PROFILE_ZONE("Particles");
    const View& view = *frame.view;
    // The camera's right and up directions: the view-projection matrix's first two rows, as
    // look_at's rows are the camera's axes and the projection only scales them.
    const Mat4& matrix = view.view_projection;
    const Vec3 right = core::normalized(
        Vec3{matrix.columns[0].x, matrix.columns[1].x, matrix.columns[2].x});
    const Vec3 up = core::normalized(
        Vec3{matrix.columns[0].y, matrix.columns[1].y, matrix.columns[2].y});

    // Blended batches farthest first, by their particles' middle, then the additive ones.
    m_batch_order.clear();
    std::size_t wanted = 0;
    for (std::uint32_t index = 0; index < frame.particles.size(); ++index) {
        const ParticleBatch& batch = frame.particles[index];
        const bool gpu = batch.gpu_instances.is_valid() && batch.gpu_count > 0;
        if (batch.particles.empty() && !gpu) {
            continue;
        }
        wanted += gpu ? batch.gpu_count : batch.particles.size();
        float key = -1.0f;
        if (batch.blend == ParticleBlend::Alpha && gpu) {
            // Particles moved on the GPU aren't seen here, so the emitter's place stands in.
            key = core::length_squared(batch.gpu_origin - view.eye);
        } else if (batch.blend == ParticleBlend::Alpha) {
            Vec3 middle{};
            for (const ParticleQuad& particle : batch.particles) {
                middle = middle + particle.position;
            }
            middle = middle / static_cast<float>(batch.particles.size());
            key = core::length_squared(middle - view.eye);
        }
        m_batch_order.emplace_back(key, index);
    }
    std::ranges::stable_sort(m_batch_order, std::ranges::greater{},
                             &std::pair<float, std::uint32_t>::first);

    const rhi::PipelineHandle pipeline =
        soft ? m_pipelines->particles_soft.get() : m_pipelines->particles.get();
    bind(commands, pipeline);
    if (soft) {
        commands.bind_texture(rhi::k_depth_read_slot, m_hdr_depth.get());
    }
    commands.bind_vertex_buffer(m_quad_corners.get());
    commands.bind_index_buffer(m_quad_indices.get(), rhi::IndexFormat::UInt32);
    const auto constants_for = [&](const ParticleBatch& batch) {
        ParticleConstants constants{
            .right = extend(right, 0.0f),
            .up = extend(up, 0.0f),
            // With soft particles, how far they fade, and the camera's near and far distances, to
            // turn depth into distance.
            .settings = Vec4{batch.texture.is_valid() ? 1.0f : 0.0f,
                             soft ? m_settings.soft_particles : 0.0f, view.z_near, view.z_far},
            .batch = Vec4{batch.blend == ParticleBlend::Additive ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f}};
        if (soft) {
            // One over the scene depth's size, to find a pixel's texel in it.
            constants.right.w = 1.0f / static_cast<float>(std::max(m_hdr_size.width, 1u));
            constants.up.w = 1.0f / static_cast<float>(std::max(m_hdr_size.height, 1u));
        }
        return constants;
    };
    std::size_t budget = k_max_particles_per_frame;
    for (const auto& [key, index] : m_batch_order) {
        const ParticleBatch& batch = frame.particles[index];
        const bool additive = batch.blend == ParticleBlend::Additive;
        if (batch.particles.empty()) {
            // Moved on the GPU (ADR 0066): the slots that may hold living particles (ADR 0079),
            // dead ones with no size, in their slots' order, read as instances from the buffer its
            // compute shader wrote this frame (ADR 0080). A run past the last slot goes on from
            // the first, in a second draw.
            const ParticleConstants constants = constants_for(batch);
            commands.push_constants(std::as_bytes(std::span(&constants, 1)));
            commands.bind_texture(batch.texture);
            const std::uint32_t slots = batch.gpu_slots > 0 ? batch.gpu_slots : batch.gpu_count;
            const std::uint32_t first = batch.gpu_first % slots;
            const std::uint32_t before_end = std::min(batch.gpu_count, slots - first);
            for (const auto [start, count] :
                 {std::pair{first, before_end}, std::pair{0u, batch.gpu_count - before_end}}) {
                if (count == 0) {
                    continue;
                }
                commands.bind_instance_buffer(batch.gpu_instances,
                                              std::uint64_t{start} * sizeof(ParticleInstance));
                commands.draw_indexed_instanced(
                    0, static_cast<std::uint32_t>(k_particle_indices.size()), count);
                ++stats.draw_calls;
            }
            stats.particles += batch.gpu_count;
            continue;
        }
        // Blended particles farthest first, so nearer ones cover them.
        m_particle_order.clear();
        for (std::uint32_t particle = 0; particle < batch.particles.size(); ++particle) {
            const float distance =
                additive ? 0.0f
                         : core::length_squared(batch.particles[particle].position - view.eye);
            m_particle_order.emplace_back(distance, particle);
        }
        if (!additive) {
            std::ranges::sort(m_particle_order, std::ranges::greater{},
                              &std::pair<float, std::uint32_t>::first);
        }
        // Over the frame's limit, the nearest are kept.
        const std::size_t taken = std::min(budget, m_particle_order.size());
        const std::size_t skipped = m_particle_order.size() - taken;
        budget -= taken;
        m_particle_instances.clear();
        for (std::size_t at = skipped; at < m_particle_order.size(); ++at) {
            const ParticleQuad& particle = batch.particles[m_particle_order[at].second];
            m_particle_instances.push_back(ParticleInstance{
                .position_size = extend(particle.position, particle.size),
                .color = particle.color,
                .turn = Vec4{std::cos(particle.rotation), std::sin(particle.rotation), 0.0f, 0.0f},
                .uv_rect = particle.uv});
        }
        if (m_particle_instances.empty()) {
            continue;
        }
        const ParticleConstants constants = constants_for(batch);
        commands.push_constants(std::as_bytes(std::span(&constants, 1)));
        commands.bind_texture(batch.texture);
        for (std::size_t first = 0; first < m_particle_instances.size();
             first += k_max_particles_per_draw) {
            const std::span<const ParticleInstance> piece = std::span(m_particle_instances)
                .subspan(first, std::min(k_max_particles_per_draw,
                                         m_particle_instances.size() - first));
            if (!commands.bind_instances(std::as_bytes(piece))) {
                budget = 0;
                break;
            }
            commands.draw_indexed_instanced(0, static_cast<std::uint32_t>(k_particle_indices.size()),
                                            static_cast<std::uint32_t>(piece.size()));
            ++stats.draw_calls;
            stats.particles += static_cast<std::uint32_t>(piece.size());
        }
    }
    stats.particles_dropped = static_cast<std::uint32_t>(wanted - stats.particles);
}

void ForwardRenderer::draw_ui(rhi::CommandList& commands, const Frame& frame, FrameStats& stats) {
    if (frame.size.width == 0 || frame.size.height == 0) {
        return;
    }
    const float width = static_cast<float>(frame.size.width);
    const float height = static_cast<float>(frame.size.height);

    for (const UiLayer& layer : frame.ui_layers) {
        if (layer.list == nullptr) {
            continue;
        }
        const ui::DrawList& list = *layer.list;
        const core::Vec2 offset = layer.offset;
        if (list.commands.empty() || list.vertices.empty()) {
            continue;
        }
        bind(commands, list.premultiplied_alpha ? m_pipelines->ui_premultiplied.get()
                                                : m_pipelines->ui.get());
        if (!commands.bind_frame_geometry(std::as_bytes(std::span(list.vertices)), list.indices)) {
            continue;
        }
        for (const ui::DrawCommand& command : list.commands) {
            if (command.index_count == 0 ||
                command.first_index + command.index_count > list.indices.size()) {
                continue;
            }
            const UiConstants constants{
                .scale = core::Vec2{2.0f / width, -2.0f / height},
                .offset = core::Vec2{-1.0f + 2.0f * (command.translation.x + offset.x) / width,
                                     1.0f - 2.0f * (command.translation.y + offset.y) / height},
                .premultiplied = list.premultiplied_alpha ? 1.0f : 0.0f,
            };
            if (command.clip.has_value()) {
                const ui::ClipRect& clip = *command.clip;
                commands.set_scissor(rhi::ScissorRect{
                    .x = clip.x + static_cast<std::int32_t>(offset.x),
                    .y = clip.y + static_cast<std::int32_t>(offset.y),
                    .width = static_cast<std::uint32_t>(std::max(clip.width, 0)),
                    .height = static_cast<std::uint32_t>(std::max(clip.height, 0)),
                });
            } else {
                commands.set_scissor(std::nullopt);
            }
            commands.bind_texture(frame.ui_texture ? frame.ui_texture(command.texture)
                                                   : rhi::TextureHandle{});
            commands.push_constants(std::as_bytes(std::span(&constants, 1)));
            commands.draw_indexed_range(command.first_index, command.index_count);
            ++stats.ui_commands;
        }
        commands.set_scissor(std::nullopt);
    }
}

bool ForwardRenderer::prepare_filter(const Frame& frame) {
    if (!frame.color_filter.has_value() || m_filter_failed || frame.size.width == 0 ||
        frame.size.height == 0) {
        m_filter_color.reset();
        m_filter_depth.reset();
        m_filter_size = {};
        return false;
    }
    const auto failed = [this](const core::Error& error) {
        DREAM_LOG_ERROR("Frames are drawn without their color filter: {}", error.message);
        m_filter_failed = true;
        m_filter_color.reset();
        m_filter_depth.reset();
        m_filter_size = {};
        return false;
    };
    // With HDR the scene has its own depth, and what is drawn after it needs none.
    const bool depth = !k_sprites_only && !m_settings.hdr_format.has_value();
    for (WindowPipeline& pipeline : m_pipelines->window) {
        if (pipeline.filtered.exists()) {
            continue;
        }
        rhi::PipelineDesc desc = pipeline.desc;
        desc.attributes = pipeline.attributes;
        desc.instance_attributes = pipeline.instance_attributes;
        desc.color_target = k_filter_format;
        desc.depth_target = depth ? std::optional(k_depth_format) : std::nullopt;
        const core::Result<rhi::PipelineHandle> created = m_device->create_pipeline(desc);
        if (!created.has_value()) {
            return failed(created.error());
        }
        pipeline.filtered = OwnedPipeline(*m_device, created.value());
    }
    // Material shaders' twins, only for those that draw into the window: without HDR.
    if (depth) {
        for (const std::unique_ptr<MaterialShader>& shader : m_material_shaders) {
            for (MaterialShader::Made& made : shader->pipelines) {
                if (made.pipeline.exists() && !made.variant.shadow && !made.filtered.exists()) {
                    if (core::Result<void> twin = make_filtered(*shader, made); !twin.has_value()) {
                        return failed(twin.error());
                    }
                }
            }
        }
    }
    if (m_filter_size == frame.size) {
        return true;
    }
    m_filter_color.reset();
    m_filter_depth.reset();
    const auto make = [&](rhi::TextureFormat format) {
        return m_device->create_texture(rhi::TextureDesc{.width = frame.size.width,
                                                         .height = frame.size.height,
                                                         .format = format,
                                                         .generate_mipmaps = false,
                                                         .render_target = true},
                                        {});
    };
    const core::Result<rhi::TextureHandle> color = make(k_filter_format);
    if (!color.has_value()) {
        return failed(color.error());
    }
    m_filter_color = OwnedTexture(*m_device, color.value());
    if (depth) {
        const core::Result<rhi::TextureHandle> made = make(k_depth_format);
        if (!made.has_value()) {
            return failed(made.error());
        }
        m_filter_depth = OwnedTexture(*m_device, made.value());
    }
    m_filter_size = frame.size;
    return true;
}

core::Result<rhi::ShaderHandle> ForwardRenderer::fog_shader(FogShader which, bool clusters) {
    const auto index = static_cast<std::size_t>(which);
    const bool newer =
        clusters && index < k_lit_fog_shaders && !m_pipelines->newer_fog_code[index].empty();
    OwnedShader& shader =
        newer ? m_pipelines->newer_fog_shaders[index] : m_pipelines->fog_shaders[index];
    if (!shader.exists()) {
        const core::Result<rhi::ShaderHandle> created = m_device->create_shader(
            k_fog_shader_files[index].ends_with(".vert") ? rhi::ShaderStage::Vertex
                                                         : rhi::ShaderStage::Fragment,
            newer ? m_pipelines->newer_fog_code[index] : m_pipelines->fog_code[index]);
        if (!created.has_value()) {
            return created.error();
        }
        shader = OwnedShader(*m_device, created.value());
    }
    return shader.get();
}

void ForwardRenderer::make_fog_twin(rhi::PipelineHandle plain) {
    const auto found = std::ranges::find(m_pipelines->fog, plain, &FogTwin::plain);
    if (found == m_pipelines->fog.end() || found->twin.exists() || found->failed) {
        return;
    }
    DREAM_PROFILE_ZONE("Make a fog pipeline");
    const auto make = [&]() -> core::Result<void> {
        rhi::PipelineDesc desc = found->desc;
        desc.attributes = found->attributes;
        desc.instance_attributes = found->instance_attributes;
        if (found->vertex.has_value()) {
            const core::Result<rhi::ShaderHandle> vertex = fog_shader(*found->vertex);
            if (!vertex.has_value()) {
                return vertex.error();
            }
            desc.vertex_shader = vertex.value();
        }
        const core::Result<rhi::ShaderHandle> fragment =
            fog_shader(found->fragment, desc.mesh_shader.is_valid());
        if (!fragment.has_value()) {
            return fragment.error();
        }
        desc.fragment_shader = fragment.value();
        core::Result<OwnedPipeline> twin = make_pipeline(desc, *m_pipelines);
        if (!twin.has_value()) {
            return twin.error();
        }
        found->twin = std::move(twin).value();
        return {};
    };
    if (const core::Result<void> made = make(); !made.has_value()) {
        DREAM_LOG_WARNING("Part of the scene has no fog: {}", made.error().message);
        found->failed = true;
    }
}

bool ForwardRenderer::prepare_fog(const Frame& frame) {
    // Places with fog of their own show in a scene whose own is clear (ADR 0186).
    const bool places = k_hd && m_settings.volumetric_fog && !frame.fog_patches.empty();
    if (!frame.view.has_value() || !frame.fog.has_value() ||
        !(frame.fog->density > 0.0f || places) || !(frame.fog->most > 0.0f)) {
        return false;
    }
    m_fog_used = true;
    // For everything in the scene, in view or not, so turning the camera makes none: with lights'
    // shadows too, once there is a light that casts them.
    const bool light_shadows = m_pipelines->lit_light_shadows.has_value() &&
                               std::ranges::any_of(frame.lights, &Light::casts_shadows);
    rhi::PipelineHandle last;
    rhi::PipelineHandle last_clusters;
    for (const MeshDraw& mesh : frame.meshes) {
        if (MaterialShader* const shader = material_shader(mesh.shader); shader != nullptr) {
            MaterialVariant variant{.alpha_mode = mesh.material.alpha_mode,
                                    .skinned = !mesh.joint_matrices.empty(),
                                    .double_sided = mesh.material.double_sided,
                                    .fog = true};
            for (const bool shadowed : {false, true}) {
                variant.light_shadows = shadowed;
                const MaterialShader::Made& made = shader->pipelines[variant.index()];
                if ((!shadowed || light_shadows) && !made.pipeline.exists() && !made.failed) {
                    // One that can't be made says so when it is drawn.
                    (void)make_material_pipeline(*shader, variant);
                }
            }
            continue;
        }
        // Parts in clusters are also drawn without, in their simpler versions.
        if (uses_clusters(mesh, false, Pass::Opaque)) {
            const rhi::PipelineHandle plain = lit_pipeline(m_pipelines->lit, mesh, true);
            if (plain != last_clusters) {
                last_clusters = plain;
                make_fog_twin(plain);
                if (light_shadows) {
                    make_fog_twin(lit_pipeline(*m_pipelines->lit_light_shadows, mesh, true));
                }
            }
        }
        const rhi::PipelineHandle plain = lit_pipeline(m_pipelines->lit, mesh);
        if (plain == last) {
            continue;
        }
        last = plain;
        make_fog_twin(plain);
        if (light_shadows) {
            make_fog_twin(lit_pipeline(*m_pipelines->lit_light_shadows, mesh));
        }
    }
    if (frame.environment.has_value() && frame.environment->background) {
        make_fog_twin(m_pipelines->sky.get());
    }
    if (!frame.particles.empty()) {
        const bool soft = m_settings.hdr_format.has_value() && m_settings.soft_particles > 0.0f &&
                          m_pipelines->particles_soft.exists();
        make_fog_twin((soft ? m_pipelines->particles_soft : m_pipelines->particles).get());
    }
    if (!frame.trails.empty()) {
        make_fog_twin(m_pipelines->trails.get());
        make_fog_twin(m_pipelines->trails_gpu.get());
    }
    return true;
}

void ForwardRenderer::bind(rhi::CommandList& commands, rhi::PipelineHandle pipeline) {
    if (m_fog_in_frame) {
        const auto found = std::ranges::find(m_pipelines->fog, pipeline, &FogTwin::plain);
        if (found != m_pipelines->fog.end() && found->twin.exists()) {
            pipeline = found->twin.get();
        }
    }
    if (m_filtering) {
        const auto found = std::ranges::find(m_pipelines->window, pipeline, &WindowPipeline::window);
        if (found != m_pipelines->window.end()) {
            pipeline = found->filtered.get();
        }
    }
    commands.bind_pipeline(pipeline);
}

void ForwardRenderer::begin_window_pass(rhi::CommandList& commands, rhi::ClearColor clear_color) {
    if (m_filtering) {
        commands.begin_render_pass(rhi::RenderTargets{.color = m_filter_color.get(),
                                                      .depth = m_filter_depth.get(),
                                                      .clear_color = clear_color});
    } else {
        commands.begin_render_pass(clear_color);
    }
}

void ForwardRenderer::end_window_pass(rhi::CommandList& commands, const Frame& frame) {
    commands.end_render_pass();
    if (!m_filtering) {
        return;
    }
    DREAM_PROFILE_ZONE("Color filter");
    const auto row = [&](auto component) {
        const std::array<Vec4, 4>& columns = frame.color_filter->columns;
        return Vec4{columns[0].*component, columns[1].*component, columns[2].*component, 0.0f};
    };
    const ColorFilterConstants constants{
        .red = row(&Vec4::x), .green = row(&Vec4::y), .blue = row(&Vec4::z)};
    commands.begin_render_pass(rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f});
    commands.bind_pipeline(m_pipelines->color_filter.get());
    commands.bind_texture(1, m_filter_color.get());
    commands.push_constants(std::as_bytes(std::span(&constants, 1)));
    commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                           static_cast<std::uint32_t>(k_screen_triangle.size()));
    commands.end_render_pass();
}

FrameStats ForwardRenderer::render_flat(rhi::CommandList& commands, const Frame& frame) {
    FrameStats stats;
    if ((!frame.meshes.empty() || !frame.particles.empty() || !frame.lights.empty()) &&
        !m_warned_3d) {
        m_warned_3d = true;
        DREAM_LOG_WARNING("The 'sprites' renderer draws only 2D: the scene's {} model parts, {} "
                          "particle effects and {} lights are left out. List 'forward' to draw "
                          "them",
                          frame.meshes.size(), frame.particles.size(), frame.lights.size());
    }
    begin_window_pass(commands, frame.clear_color);
    if (frame.sprite_view.has_value()) {
        draw_sprites(commands, frame, stats);
        // Debug lines, such as Physics2D's, in the 2D camera's view.
        FrameUniforms flat{};
        flat.view_projection = *frame.sprite_view;
        commands.set_uniforms(std::as_bytes(std::span(&flat, 1)));
        draw_lines(commands, frame.lines, stats);
    }
    draw_ui(commands, frame, stats);
    end_window_pass(commands, frame);
    DREAM_PROFILE_VALUE("Debug lines", stats.lines);
    DREAM_PROFILE_VALUE("UI draw commands", stats.ui_commands);
    return stats;
}

FrameStats ForwardRenderer::render(rhi::CommandList& commands, const Frame& frame) {
    DREAM_PROFILE_ZONE("Draw scene");
    FrameStats stats;
    if (m_pipelines == nullptr) {
        // No shaders yet: the window is only cleared.
        commands.begin_render_pass(frame.clear_color);
        commands.end_render_pass();
        return stats;
    }
    if constexpr (k_hd) {
        if (!frame.fog.has_value() && !frame.fog_patches.empty() && m_settings.volumetric_fog) {
            // Clear, for the places with fog of their own to be in (ADR 0186).
            Frame clear = frame;
            clear.fog = Fog{.density = 0.0f};
            return render(commands, clear);
        }
    }
    // Before the filter's, which makes a twin of every pipeline that draws into the window.
    m_fog_in_frame = !k_sprites_only && prepare_fog(frame);
    m_filtering = prepare_filter(frame);
    if constexpr (k_sprites_only) {
        return render_flat(commands, frame);
    } else {
        return render_scene(commands, frame);
    }
}

OwnedTexture ForwardRenderer::make_target(platform::SurfaceSize size, rhi::TextureFormat format) {
    const core::Result<rhi::TextureHandle> texture = m_device->create_texture(
        rhi::TextureDesc{
            .width = size.width, .height = size.height, .format = format, .render_target = true},
        {});
    if (!texture.has_value()) {
        DREAM_LOG_ERROR("Could not make one of the renderer's targets: {}",
                        texture.error().message);
        return {};
    }
    return OwnedTexture(*m_device, texture.value());
}

void ForwardRenderer::make_hd_targets(platform::SurfaceSize size) {
    m_motion.reset();
    m_half_occlusion.reset();
    m_occlusion.reset();
    m_ray_noise.reset();
    m_ray_light.reset();
    reset_bounces();
    m_history = {};
    m_history_usable = false;
    m_last_scene.reset();
    m_last_scene_view.reset();
    // Made again by the next frame with water, or with decals.
    m_water_scene.reset();
    m_decal_color.reset();
    m_decal_surface.reset();
    if (!m_prepass) {
        return;
    }
    m_motion = make_target(size, k_motion_format);
    if (!m_motion.exists()) {
        return;
    }
    if (m_settings.ambient_occlusion) {
        m_half_occlusion =
            make_target({(size.width + 1) / 2, (size.height + 1) / 2}, k_occlusion_format);
        m_occlusion = make_target(size, k_occlusion_format);
        if (!m_half_occlusion.exists() || !m_occlusion.exists()) {
            m_occlusion.reset();
        }
    }
    if (m_ray_scene != nullptr && m_settings.ray_shadows) {
        m_ray_noise = make_target(size, k_occlusion_format);
        m_ray_light = make_target(size, k_occlusion_format);
    }
    // An upscaler that adds up frames keeps its own.
    if (m_settings.temporal && !m_adds_up) {
        for (OwnedTexture& history : m_history) {
            history = make_target(size, k_history_format);
        }
        if (!m_history[0].exists() || !m_history[1].exists()) {
            m_history = {};
        }
    }
    const bool bounces = m_ray_scene != nullptr && m_settings.ray_bounces();
    if (m_settings.screen_reflections || bounces) {
        m_last_scene = make_target(size, k_history_format);
    }
    if (bounces) {
        bool all = true;
        const auto make = [&](OwnedTexture& target, platform::SurfaceSize its_size) {
            target = make_target(its_size, k_history_format);
            all = all && target.exists();
        };
        if (m_settings.ray_reflections) {
            make(m_ray_surface, size);
            make(m_mirror, size);
            make(m_mirror_history[0], size);
            make(m_mirror_history[1], size);
        }
        if (m_settings.ray_light) {
            const platform::SurfaceSize half = half_size(size);
            make(m_bounce_light[0], half);
            make(m_bounce_light[1], half);
            make(m_bounce_light_history[0], half);
            make(m_bounce_light_history[1], half);
        }
        make(m_bounces, {size.width, size.height * 2});
        if (!all) {
            // Too little memory: the frame is drawn without them.
            reset_bounces();
        }
    }
}

core::Result<BakedRoomId> ForwardRenderer::load_baked_light(BakedRoom room) {
    if (!draws_baked_light()) {
        return SceneRenderer::load_baked_light(std::move(room));
    }
    const auto& points = room.points;
    const bool any = points[0] > 0 || points[1] > 0 || points[2] > 0;
    if (any && std::ranges::any_of(points,
                                   [](std::uint32_t count) { return count < 2 || count > 1024; })) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A room's light has 2 to 1024 points along each axis, or none"};
    }
    const std::uint32_t rows = baked_point_rows(points) + (room.picture ? k_baked_picture_rows : 0);
    constexpr std::size_t k_row_bytes = k_baked_width * k_baked_texel_bytes;
    if (rows == 0 || room.texels == nullptr || room.texels->size() != rows * k_row_bytes) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "A room's light has no texels, or not as many as its points take"};
    }
    // The first gap that is large enough.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> taken;
    for (const auto& [id, other] : m_rooms) {
        taken.emplace_back(other.first_row, other.rows);
    }
    std::ranges::sort(taken);
    std::uint32_t first = 0;
    for (const auto& [start, size] : taken) {
        if (start - first >= rows) {
            break;
        }
        first = start + size;
    }
    if (first + rows > m_settings.baked_light_rows) {
        return core::Error{
            core::ErrorCode::InvalidArgument,
            std::format("There is no space for a room's light, which takes {} rows: raise "
                        "'renderer.baked_light_rows', now {}, or have fewer rooms loaded",
                        rows, m_settings.baked_light_rows)};
    }
    if (!m_room_light.exists()) {
        const core::Result<rhi::TextureHandle> texture = m_device->create_texture(
            rhi::TextureDesc{.width = k_baked_width,
                             .height = m_settings.baked_light_rows,
                             .format = rhi::TextureFormat::Rgba16Float,
                             .generate_mipmaps = false,
                             .dynamic = true},
            std::vector<std::byte>(m_settings.baked_light_rows * k_row_bytes));
        if (!texture.has_value()) {
            return texture.error();
        }
        m_room_light = OwnedTexture(*m_device, texture.value());
    }
    m_rooms[++m_last_room] =
        Room{.light = std::move(room), .first_row = first, .rows = rows, .uploaded = 0};
    return m_last_room;
}

void ForwardRenderer::upload_rooms(rhi::CommandList& commands) {
    std::uint32_t left = k_room_rows_a_frame;
    for (auto& [id, room] : m_rooms) {
        const std::uint32_t rows = std::min(room.rows - room.uploaded, left);
        if (rows == 0) {
            continue;
        }
        constexpr std::size_t k_row_bytes = k_baked_width * k_baked_texel_bytes;
        commands.update_texture(
            m_room_light.get(), room.first_row + room.uploaded,
            std::span(*room.light.texels).subspan(room.uploaded * k_row_bytes, rows * k_row_bytes));
        room.uploaded += rows;
        left -= rows;
        if (room.uploaded == room.rows) {
            room.light.texels.reset();
        }
    }
}

void ForwardRenderer::prepare_rooms(const Frame& frame, const core::Frustum& bounds,
                                    FrameStats& stats) {
    // Those in view and ready, nearest first.
    m_room_order.clear();
    for (std::uint32_t index = 0; index < frame.baked_light.size(); ++index) {
        const BakedLight& light = frame.baked_light[index];
        const auto found = m_rooms.find(light.room);
        if (found == m_rooms.end() || found->second.uploaded < found->second.rows) {
            continue;
        }
        const std::optional<Mat4> to_world = core::inverse(light.to_room);
        const Vec3 reach = light.half_size + Vec3{light.fade, light.fade, light.fade};
        if (!to_world.has_value() ||
            !core::intersects(bounds,
                              core::transformed(*to_world, core::Aabb{reach * -1.0f, reach}))) {
            continue;
        }
        const Vec3 eye = core::transform_point(light.to_room, frame.view->eye);
        const Vec3 outside{std::max(std::abs(eye.x) - light.half_size.x, 0.0f),
                           std::max(std::abs(eye.y) - light.half_size.y, 0.0f),
                           std::max(std::abs(eye.z) - light.half_size.z, 0.0f)};
        m_room_order.emplace_back(core::length(outside), index);
    }
    std::ranges::stable_sort(m_room_order, {}, &std::pair<float, std::uint32_t>::first);
    const std::size_t count = std::min<std::size_t>(m_room_order.size(), k_most_rooms);
    stats.baked_rooms = static_cast<std::uint32_t>(count);
    m_light_data[2].w = static_cast<float>(count);
    for (std::size_t place = 0; place < count; ++place) {
        const BakedLight& light = frame.baked_light[m_room_order[place].second];
        const Room& room = m_rooms.at(light.room);
        Vec4* const texels = &m_light_data[k_first_room_texel + place * k_texels_per_room];
        const std::array<Vec4, 4>& columns = light.to_room.columns;
        texels[0] = {columns[0].x, columns[1].x, columns[2].x, columns[3].x};
        texels[1] = {columns[0].y, columns[1].y, columns[2].y, columns[3].y};
        texels[2] = {columns[0].z, columns[1].z, columns[2].z, columns[3].z};
        texels[3] = extend(light.half_size, std::max(light.fade, 1e-3f));
        texels[4] = {static_cast<float>(room.light.points[0]),
                     static_cast<float>(room.light.points[1]),
                     static_cast<float>(room.light.points[2]), light.inset};
        const auto first = static_cast<float>(room.first_row);
        texels[5] = {room.light.points[0] == 0 ? -1.0f
                     : room.light.picture      ? first + static_cast<float>(k_baked_picture_rows)
                                               : first,
                     room.light.picture ? first : -1.0f, std::max(light.brightness, 0.0f),
                     static_cast<float>(m_settings.baked_light_rows)};
        texels[6] = extend(light.eye, 0.0f);
    }
    Vec4* const texels =
        &m_light_data[k_first_room_texel + std::size_t{k_most_rooms} * k_texels_per_room];
    texels[4] = {};
    texels[5] = {static_cast<float>(m_hdr_size.width), static_cast<float>(m_hdr_size.height), 0.0f,
                 0.0f};
    if (m_last_scene.exists() && m_last_scene_view.has_value()) {
        std::ranges::copy(m_last_scene_view->columns, texels);
        // Without anti-aliasing to smooth it, the noise stands still.
        const float turn = m_settings.temporal
                               ? static_cast<float>(m_frame_number % k_jitter_cycle) * 0.61803399f
                               : 0.0f;
        texels[4] = {m_settings.screen_reflections ? 1.0f : 0.0f, turn - std::floor(turn),
                     m_settings.reflection_distance, 1.0f};
    }
    if (m_bounces_in_frame) {
        prepare_bounce_lamps(frame);
    }
}

void ForwardRenderer::keep_scene(rhi::CommandList& commands, rhi::TextureHandle scene,
                                 const Mat4& seen) {
    if (!m_last_scene.exists() || !m_pipelines->last_scene.exists()) {
        return;
    }
    DREAM_PROFILE_ZONE("Keep the scene for reflections");
    draw_screen(commands, m_pipelines->last_scene.get(), m_last_scene.get(), m_hdr_size,
                [&] { commands.bind_texture(scene); });
    m_last_scene_view = seen;
}

View ForwardRenderer::scene_view(const Frame& frame) const {
    View view = *frame.view;
    if (m_settings.temporal && (m_history[0].exists() || m_adds_up)) {
        // A pixel is two over the size in clip space, which has up where the picture has down.
        const core::Vec2 by = jitter(frame.size);
        view.view_projection = moved_on_screen(
            view.view_projection, core::Vec2{by.x * 2.0f / static_cast<float>(m_hdr_size.width),
                                             by.y * -2.0f / static_cast<float>(m_hdr_size.height)});
    }
    return view;
}

core::Vec2 ForwardRenderer::jitter(platform::SurfaceSize window) const {
    std::uint32_t cycle = k_jitter_cycle;
    if (m_adds_up) {
        // The fewer pixels are drawn, the more frames it takes until all of the window's had their
        // share.
        const float pixels = static_cast<float>(window.width) * static_cast<float>(window.height);
        const float drawn =
            static_cast<float>(m_hdr_size.width) * static_cast<float>(m_hdr_size.height);
        cycle = std::clamp(static_cast<std::uint32_t>(std::ceil(8.0f * pixels / drawn)),
                           k_jitter_cycle, k_most_jitter_cycle);
    }
    const auto place = static_cast<std::uint32_t>(m_frame_number % cycle);
    return core::Vec2{halton(place, 2) - 0.5f, 0.5f - halton(place, 3)};
}

void ForwardRenderer::prepare_motion(rhi::CommandList& commands, const Frame& frame) {
    DREAM_PROFILE_ZONE("Prepare motion");
    const std::size_t first_last_joint =
        k_first_joint_texel +
        std::size_t{joint_rows(m_settings.max_skinned_joints)} * k_light_texture_width;
    // The joints a frame ago start as this frame's, for parts that weren't there.
    const std::size_t joint_texels = std::size_t{m_joint_rows_used} * k_light_texture_width;
    const std::span<Vec4> joints =
        std::span(m_light_data).subspan(k_first_joint_texel, joint_texels);
    const std::span<Vec4> last_joints =
        std::span(m_light_data).subspan(joint_texels > 0 ? first_last_joint : 0, joint_texels);
    std::ranges::copy(joints, last_joints.begin());

    m_prepass_instances.resize(frame.meshes.size());
    std::uint32_t poses_done = 0;
    for (std::size_t index = 0; index < frame.meshes.size(); ++index) {
        const MeshDraw& mesh = frame.meshes[index];
        std::optional<std::uint32_t> first_joint;
        if (!mesh.joint_matrices.empty() && m_joint_start[index] >= 0.0f) {
            first_joint = static_cast<std::uint32_t>(m_joint_start[index]) - k_first_joint_texel;
        }
        Mat4 last_model = mesh.model;
        if (mesh.id != 0) {
            LastPart& last = m_last_parts[mesh.id];
            // Drawn in the frame before, and not longer ago.
            if (last.frame != 0 && last.frame + 1 == m_frame_number) {
                last_model = last.model;
                // Parts of one skin share a pose, which prepare_joints placed in the parts' order,
                // so each is copied for the first of them.
                if (first_joint.has_value() && *first_joint >= poses_done &&
                    last.first_joint.has_value()) {
                    const std::size_t texels =
                        std::min(mesh.joint_matrices.size(), k_max_joints) * k_texels_per_joint;
                    if (*last.first_joint + texels <= m_last_joints.size()) {
                        std::ranges::copy(
                            std::span(m_last_joints).subspan(*last.first_joint, texels),
                            last_joints.begin() + static_cast<std::ptrdiff_t>(*first_joint));
                    }
                    poses_done = *first_joint + static_cast<std::uint32_t>(texels);
                }
            }
            last =
                LastPart{.model = mesh.model, .frame = m_frame_number, .first_joint = first_joint};
        }
        // As hd_prepass.slang reads an instance: the model matrix, with the base color's alpha in
        // the last column's w; three rows of the last frame's, in the normals' place; then the
        // normals' matrix, with the alpha cutoff in its first column's w.
        const InstanceData& lit = m_instances[index];
        InstanceData& first = m_prepass_instances[index];
        first.model = lit.model;
        const float alpha = mesh.material.base_color.w;
        first.model[3].w = mesh.takes_decals ? alpha : -1.0f - alpha;
        const std::array<Vec4, 4>& columns = last_model.columns;
        first.normals = {Vec4{columns[0].x, columns[1].x, columns[2].x, columns[3].x},
                         Vec4{columns[0].y, columns[1].y, columns[2].y, columns[3].y},
                         Vec4{columns[0].z, columns[1].z, columns[2].z, columns[3].z}};
        first.base_color = lit.normals[0];
        first.material = lit.normals[1];
        first.emissive = lit.normals[2];
    }
    m_last_joints.assign(joints.begin(), joints.end());
    // Forgets parts that are gone, once they are as many as those that aren't.
    if (m_last_parts.size() > 2 * frame.meshes.size() + 256) {
        std::erase_if(m_last_parts,
                      [&](const auto& part) { return part.second.frame != m_frame_number; });
    }
    if (joint_texels > 0) {
        commands.update_texture(
            m_light_texture.get(),
            static_cast<std::uint32_t>(first_last_joint / k_light_texture_width),
            std::as_bytes(last_joints));
    }
}

void ForwardRenderer::draw_screen(rhi::CommandList& commands, rhi::PipelineHandle pipeline,
                                  rhi::TextureHandle target, platform::SurfaceSize size,
                                  const std::function<void()>& bind_textures) {
    m_screen.size.z = static_cast<float>(size.width);
    m_screen.size.w = static_cast<float>(size.height);
    commands.begin_render_pass(rhi::RenderTargets{.color = target, .clear_depth = std::nullopt});
    commands.bind_pipeline(pipeline);
    commands.set_uniforms(std::as_bytes(std::span(&m_screen, 1)));
    commands.bind_texture(rhi::k_depth_read_slot, m_hdr_depth.get());
    bind_textures();
    commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                           static_cast<std::uint32_t>(k_screen_triangle.size()));
    commands.end_render_pass();
}

void ForwardRenderer::place_screen(const View& plain, const Mat4& drawn, const Mat4& last) {
    const Mat4 clip_to_world = core::inverse(drawn).value_or(Mat4{});
    const Vec4 middle = clip_to_world * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    const Vec3 forward =
        core::normalized(Vec3{middle.x, middle.y, middle.z} * (1.0f / middle.w) - plain.eye);
    // The view's rows are the camera's axes, scaled by the projection.
    const Mat4& matrix = plain.view_projection;
    const Vec3 across{matrix.columns[0].x, matrix.columns[1].x, matrix.columns[2].x};
    const Vec3 above{matrix.columns[0].y, matrix.columns[1].y, matrix.columns[2].y};
    m_screen = ScreenUniforms{
        .clip_to_world = clip_to_world,
        .clip_to_last = last * core::inverse(plain.view_projection).value_or(Mat4{}),
        .eye = extend(plain.eye, plain.z_near),
        .forward = extend(forward, plain.z_far),
        .right = extend(core::normalized(across), core::length(across) * 0.5f),
        .up = extend(core::normalized(above), core::length(above) * 0.5f),
        .size = Vec4{static_cast<float>(m_hdr_size.width), static_cast<float>(m_hdr_size.height),
                     0.0f, 0.0f},
        .occlusion =
            Vec4{m_settings.occlusion_radius, m_settings.occlusion_strength,
                 m_settings.temporal ? static_cast<float>(m_frame_number % k_jitter_cycle) : 0.0f,
                 0.0f},
        .temporal = Vec4{},
        .rays = Vec4{},
        .ray_lamp_offsets = Vec4{},
        .bounces = Vec4{}};
}

void ForwardRenderer::prepare_rays(rhi::CommandList& commands, const Frame& frame,
                                   FrameStats& stats) {
    const std::span<const MeshDraw> meshes = frame.meshes;
    m_hit_by_rays.assign(meshes.size(), 0);
    const bool any_light =
        (frame.sun.has_value() && frame.sun->casts_shadows) ||
        std::ranges::any_of(frame.lights, [](const Light& light) { return light.casts_shadows; });
    if (m_ray_scene == nullptr) {
        return;
    }
    const bool shadows = m_settings.ray_shadows && any_light && m_shadow_map.exists() &&
                         m_ray_noise.exists() && m_ray_light.exists() &&
                         m_pipelines->shadow_rays.exists() && m_pipelines->shadow_blur.exists();
    const bool bounces = m_bounces.exists() && m_light_texture.exists() &&
                         m_pipelines->bounces.exists() && m_pipelines->last_scene.exists();
    if (!shadows && !bounces) {
        return;
    }
    DREAM_PROFILE_ZONE("Ray scene");
    m_solids.clear();
    m_solid_parts.clear();
    m_moved_now.clear();
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        const MeshDraw& mesh = meshes[index];
        const MeshMaterial& material = mesh.material;
        const std::array<Vec4, 4>& columns = mesh.model.columns;
        // What a game's shader moves, only that shader can move; and what is squeezed flat has no
        // inside for rays to be turned into.
        if (material.alpha_mode == AlphaMode::Blend || (!mesh.casts_shadows && !bounces) ||
            casts_material_shadow(mesh) || m_chosen[index].index_count == 0 ||
            core::dot(core::cross(Vec3{columns[0].x, columns[0].y, columns[0].z},
                                  Vec3{columns[1].x, columns[1].y, columns[1].z}),
                      Vec3{columns[2].x, columns[2].y, columns[2].z}) == 0.0f) {
            continue;
        }
        rhi::BufferHandle vertices = mesh.vertices;
        const bool moved =
            !mesh.joint_matrices.empty() || mesh.reshaped || m_moved.contains(mesh.id);
        if (moved) {
            vertices = move_vertices(commands, mesh);
            if (!vertices.is_valid()) {
                continue;
            }
        }
        const bool has_holes = material.alpha_mode == AlphaMode::Mask;
        // The version that is drawn, so that a surface isn't in the shadow of a simpler one.
        m_solids.push_back(
            {.mask = static_cast<std::uint8_t>(k_ray_sight_mask |
                                               (mesh.casts_shadows ? k_ray_shadow_mask : 0)),
             .has_holes = has_holes,
             .changes = moved,
             .vertices = vertices,
             .vertex_stride =
                 moved ? k_moved_vertex_bytes : static_cast<std::uint32_t>(sizeof(MeshVertex)),
             .indices = mesh.indices,
             .first_index = m_chosen[index].first_index,
             .index_count = m_chosen[index].index_count,
             .to_world = mesh.model,
             .textures = {material.base_color_texture, material.normal_texture,
                          material.metallic_roughness_texture, material.emissive_texture},
             .values = {material.base_color.x, material.base_color.y, material.base_color.z,
                        material.base_color.w, material.emissive.x, material.emissive.y,
                        material.emissive.z, has_holes ? material.alpha_cutoff : 0.0f,
                        material.metallic, material.roughness, material.normal_scale,
                        material_features(material)}});
        m_solid_parts.push_back(static_cast<std::uint32_t>(index));
    }
    std::erase_if(m_moved, [&](const auto& entry) {
        return entry.second.last_frame + k_moved_frames_kept < m_frame_number;
    });
    m_solids_included.assign(m_solids.size(), 0);
    if (!m_ray_scene->build(commands, m_solids, m_solids_included)) {
        return;
    }
    for (std::size_t at = 0; at < m_solids.size(); ++at) {
        m_hit_by_rays[m_solid_parts[at]] = m_solids_included[at];
        stats.ray_solids += m_solids_included[at];
    }
    m_rays_in_frame = shadows;
    m_bounces_in_frame = bounces;
}

rhi::BufferHandle ForwardRenderer::move_vertices(rhi::CommandList& commands, const MeshDraw& mesh) {
    // Parts of one character share their vertices and pose, so they are moved once.
    const Mat4* const pose = mesh.joint_matrices.data();
    for (const MovedNow& now : m_moved_now) {
        if (now.from == mesh.vertices && now.pose == pose) {
            return now.to;
        }
    }
    if (mesh.id == 0 || mesh.vertex_count == 0 || !m_pipelines->move_vertices.exists()) {
        return {};
    }
    Moved& moved = m_moved[mesh.id];
    if (!moved.vertices.exists() || moved.count != mesh.vertex_count) {
        const std::vector<std::byte> empty(std::size_t{mesh.vertex_count} * k_moved_vertex_bytes);
        const core::Result<rhi::BufferHandle> made =
            m_device->create_buffer(rhi::BufferUsage::Storage, empty);
        if (!made.has_value()) {
            m_moved.erase(mesh.id);
            return {};
        }
        moved.vertices = OwnedBuffer(*m_device, made.value());
        moved.count = mesh.vertex_count;
    }
    moved.last_frame = m_frame_number;
    const std::size_t joints = std::min(mesh.joint_matrices.size(), k_max_joints);
    m_move_uniforms.counts = {mesh.vertex_count, static_cast<std::uint32_t>(joints), 0, 0};
    for (std::size_t joint = 0; joint < joints; ++joint) {
        const std::array<Vec4, 4>& columns = pose[joint].columns;
        m_move_uniforms.joints[joint * 3] = {columns[0].x, columns[1].x, columns[2].x,
                                             columns[3].x};
        m_move_uniforms.joints[joint * 3 + 1] = {columns[0].y, columns[1].y, columns[2].y,
                                                 columns[3].y};
        m_move_uniforms.joints[joint * 3 + 2] = {columns[0].z, columns[1].z, columns[2].z,
                                                 columns[3].z};
    }
    commands.set_draw_uniforms(std::as_bytes(std::span(&m_move_uniforms, 1))
                                   .first(offsetof(MoveUniforms, joints) +
                                          std::max<std::size_t>(joints, 1) * 3 * sizeof(Vec4)));
    commands.bind_storage_buffer(0, mesh.vertices);
    commands.bind_storage_buffer(1, moved.vertices.get());
    commands.dispatch(m_pipelines->move_vertices.get(), {(mesh.vertex_count + 63) / 64, 1, 1});
    commands.bind_storage_buffer(0, {});
    commands.bind_storage_buffer(1, {});
    m_moved_now.push_back({.from = mesh.vertices, .pose = pose, .to = moved.vertices.get()});
    return moved.vertices.get();
}

void ForwardRenderer::prepare_bounce_lamps(const Frame& frame) {
    // Those whose reach is nearest to the camera, in view or not, as rays go anywhere.
    m_bounce_lamp_order.clear();
    for (std::uint32_t index = 0; index < frame.lights.size(); ++index) {
        const Light& light = frame.lights[index];
        if (light.intensity > 0.0f && light.range > 0.0f) {
            m_bounce_lamp_order.emplace_back(
                core::length(light.position - frame.view->eye) - light.range, index);
        }
    }
    const std::size_t count =
        std::min<std::size_t>(m_bounce_lamp_order.size(), k_most_bounce_lamps);
    std::ranges::partial_sort(m_bounce_lamp_order,
                              m_bounce_lamp_order.begin() + static_cast<std::ptrdiff_t>(count));
    Vec4* const texels =
        &m_light_data[k_first_room_texel + std::size_t{k_most_rooms} * k_texels_per_room +
                      k_last_scene_texels];
    texels[0] = {static_cast<float>(count), 0.0f, 0.0f, 0.0f};
    for (std::size_t at = 0; at < count; ++at) {
        const Light& light = frame.lights[m_bounce_lamp_order[at].second];
        const bool spot = light.type == LightType::Spot;
        texels[1 + at * 3] = extend(light.position, light.range);
        texels[2 + at * 3] =
            extend(light.color * light.intensity,
                   spot ? std::cos(std::max(light.outer_angle, light.inner_angle)) : -2.0f);
        texels[3 + at * 3] =
            extend(spot ? core::normalized(light.direction) : Vec3{}, std::cos(light.inner_angle));
    }
}

float ForwardRenderer::light_frames(const Frame& frame) {
    m_lights_now.clear();
    if (frame.sun.has_value()) {
        m_lights_now.emplace_back(frame.sun->direction, frame.sun->color * frame.sun->intensity);
    }
    for (const Light& light : frame.lights) {
        m_lights_now.emplace_back(light.position, light.color * light.intensity);
    }
    // A sun that crosses the sky in minutes changes less than this in a frame.
    bool changed = m_lights_now.size() != m_lights_before.size();
    for (std::size_t at = 0; !changed && at < m_lights_now.size(); ++at) {
        const auto& [place, color] = m_lights_now[at];
        const auto& [old_place, old_color] = m_lights_before[at];
        changed = core::length(place - old_place) > 0.003f ||
                  core::length(color - old_color) >
                      0.02f * std::max(core::length(color), core::length(old_color));
    }
    std::swap(m_lights_before, m_lights_now);
    // Back to many little by little, as what is left of the old light fades.
    m_light_frames =
        changed ? k_fewest_light_frames : std::min(m_light_frames + 1.0f, k_most_light_frames);
    return m_light_frames;
}

void ForwardRenderer::draw_ray_pass(rhi::CommandList& commands, const FrameUniforms& uniforms,
                                    rhi::PipelineHandle pipeline, rhi::TextureHandle target,
                                    platform::SurfaceSize size,
                                    const std::function<void()>& bind_textures) {
    m_screen.size.z = static_cast<float>(size.width);
    m_screen.size.w = static_cast<float>(size.height);
    commands.begin_render_pass(rhi::RenderTargets{.color = target, .clear_depth = std::nullopt});
    commands.bind_pipeline(pipeline);
    commands.set_uniforms(std::as_bytes(std::span(&uniforms, 1)));
    commands.set_draw_uniforms(std::as_bytes(std::span(&m_screen, 1)));
    commands.bind_texture(rhi::k_depth_read_slot, m_hdr_depth.get());
    commands.bind_texture(k_motion_slot, m_motion.get());
    bind_textures();
    commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                           static_cast<std::uint32_t>(k_screen_triangle.size()));
    commands.end_render_pass();
}

void ForwardRenderer::draw_bounces(rhi::CommandList& commands, const Frame& frame,
                                   const FrameUniforms& uniforms, bool decals) {
    DREAM_PROFILE_ZONE("Reflections and light by rays");
    const bool reflects = m_mirror.exists();
    const bool lights = m_bounce_light[0].exists();
    const float light_frames_now = light_frames(frame);
    const std::size_t older = m_newest_bounce;
    m_newest_bounce = 1 - older;
    m_screen.temporal.y = m_bounce_history_usable ? 1.0f : 0.0f;
    m_screen.rays.y = m_settings.ray_lamp_radius;
    m_screen.bounces = {0.0f, lights ? static_cast<float>(m_settings.ray_light_samples) : 0.0f,
                        m_settings.ray_reflection_roughness,
                        static_cast<float>(m_frame_number % 1024)};
    // What light_from reads, which the lights' texture has a slot of its own for here.
    const auto bind_light = [&] {
        if (uniforms.environment.x > 0.0f) {
            commands.bind_texture(k_environment_slot, frame.environment->radiance);
        }
        if (m_room_light.exists()) {
            commands.bind_texture(k_room_slot, m_room_light.get());
        }
        if (m_last_scene_view.has_value()) {
            commands.bind_texture(k_last_scene_slot, m_last_scene.get());
        }
        commands.bind_texture(k_decal_color_slot, m_light_texture.get());
        if (reflects) {
            commands.bind_texture(k_decal_surface_slot, m_ray_surface.get());
        }
    };
    if (reflects) {
        m_screen.bounces.x = decals ? 1.0f : 0.0f;
        draw_ray_pass(commands, uniforms, m_pipelines->ray_surface.get(), m_ray_surface.get(),
                      m_hdr_size, [&] {
                          if (decals) {
                              commands.bind_texture(k_decal_color_slot, m_decal_color.get());
                              commands.bind_texture(k_decal_surface_slot, m_decal_surface.get());
                          }
                      });
        draw_ray_pass(commands, uniforms, m_pipelines->mirror.get(), m_mirror.get(), m_hdr_size,
                      bind_light);
        draw_ray_pass(commands, uniforms, m_pipelines->mirror_sum.get(),
                      m_mirror_history[m_newest_bounce].get(), m_hdr_size, [&] {
                          bind_light();
                          commands.bind_texture(m_mirror.get());
                          commands.bind_texture(k_screen_slot, m_mirror_history[older].get());
                      });
    }
    if (lights) {
        const platform::SurfaceSize half = half_size(m_hdr_size);
        draw_ray_pass(commands, uniforms, m_pipelines->bounce_light.get(), m_bounce_light[0].get(),
                      half, bind_light);
        m_screen.bounces.x = light_frames_now;
        draw_ray_pass(commands, uniforms, m_pipelines->bounce_light_sum.get(),
                      m_bounce_light_history[m_newest_bounce].get(), half, [&] {
                          bind_light();
                          commands.bind_texture(m_bounce_light[0].get());
                          commands.bind_texture(k_screen_slot, m_bounce_light_history[older].get());
                      });
        // From the sum, which stays as it is for the next frame, then back and forth.
        rhi::TextureHandle from = m_bounce_light_history[m_newest_bounce].get();
        for (std::size_t run = 0; run < k_smoothing_runs; ++run) {
            const rhi::TextureHandle to = m_bounce_light[run % 2].get();
            m_screen.bounces.x = static_cast<float>(1u << run);
            draw_ray_pass(commands, uniforms, m_pipelines->bounce_light_smooth.get(), to, half,
                          [&] { commands.bind_texture(from); });
            from = to;
        }
    }
    m_screen.bounces.x = reflects ? 1.0f : 0.0f;
    draw_ray_pass(commands, uniforms, m_pipelines->bounces.get(), m_bounces.get(),
                  {m_hdr_size.width, m_hdr_size.height * 2}, [&] {
                      if (reflects) {
                          commands.bind_texture(m_mirror_history[m_newest_bounce].get());
                          commands.bind_texture(k_decal_surface_slot, m_ray_surface.get());
                      }
                      if (lights) {
                          commands.bind_texture(k_screen_slot,
                                                m_bounce_light[(k_smoothing_runs - 1) % 2].get());
                      }
                  });
    m_bounce_history_usable = true;
}

void ForwardRenderer::draw_ray_shadows(rhi::CommandList& commands, const FrameUniforms& uniforms,
                                       bool sun, bool leftovers) {
    DREAM_PROFILE_ZONE("Shadows by rays");
    m_screen.rays = Vec4{std::tan(core::radians(m_settings.ray_sun_size * 0.5f)),
                         m_settings.ray_lamp_radius, static_cast<float>(m_settings.ray_samples),
                         (sun ? 1.0f : 0.0f) + (leftovers ? 2.0f : 0.0f)};
    for (std::size_t lamp = 0; lamp < m_ray_lamps.size(); ++lamp) {
        m_screen.ray_lamps[lamp * 3] = m_ray_lamps[lamp].position_range;
        m_screen.ray_lamps[lamp * 3 + 1] = m_ray_lamps[lamp].direction_outer;
        m_screen.ray_lamps[lamp * 3 + 2] = m_ray_lamps[lamp].square;
        (lamp == 0 ? m_screen.ray_lamp_offsets.x : m_screen.ray_lamp_offsets.y) =
            m_ray_lamps[lamp].normal_offset;
    }
    draw_ray_pass(commands, uniforms, m_pipelines->shadow_rays.get(), m_ray_noise.get(), m_hdr_size,
                  [] {});
    draw_ray_pass(commands, uniforms, m_pipelines->shadow_blur.get(), m_ray_light.get(), m_hdr_size,
                  [&] {
                      commands.bind_texture(m_ray_noise.get());
                      if (leftovers) {
                          commands.bind_texture(rhi::k_shadow_slot, m_leftover_map.get());
                      }
                      if (m_occlusion.exists()) {
                          commands.bind_texture(k_screen_slot, m_occlusion.get());
                      }
                  });
}

core::Result<void> ForwardRenderer::make_water_grid() {
    constexpr std::uint32_t k_points = k_water_grid_cells + 1;
    std::vector<Vec3> points;
    points.reserve(std::size_t{k_points} * k_points);
    const auto line = [](std::uint32_t at) {
        return static_cast<float>(at) / static_cast<float>(k_water_grid_cells) * 2.0f - 1.0f;
    };
    for (std::uint32_t z = 0; z < k_points; ++z) {
        for (std::uint32_t x = 0; x < k_points; ++x) {
            points.push_back({line(x), 0.0f, line(z)});
        }
    }
    std::vector<std::uint32_t> indices;
    indices.reserve(std::size_t{k_water_grid_cells} * k_water_grid_cells * 6);
    for (std::uint32_t z = 0; z < k_water_grid_cells; ++z) {
        for (std::uint32_t x = 0; x < k_water_grid_cells; ++x) {
            const std::uint32_t first = z * k_points + x;
            indices.insert(indices.end(), {first, first + k_points, first + k_points + 1, first,
                                           first + k_points + 1, first + 1});
        }
    }
    const core::Result<rhi::BufferHandle> grid =
        m_device->create_buffer(rhi::BufferUsage::Vertex, std::as_bytes(std::span(points)));
    if (!grid.has_value()) {
        return grid.error();
    }
    m_water_grid = OwnedBuffer(*m_device, grid.value());
    const core::Result<rhi::BufferHandle> order =
        m_device->create_buffer(rhi::BufferUsage::Index, std::as_bytes(std::span(indices)));
    if (!order.has_value()) {
        m_water_grid.reset();
        return order.error();
    }
    m_water_grid_indices = OwnedBuffer(*m_device, order.value());
    m_water_grid_count = static_cast<std::uint32_t>(indices.size());
    return {};
}

bool ForwardRenderer::prepare_water(const Frame& frame, const core::Frustum* bounds) {
    m_water_in_view.clear();
    if (frame.water.empty() || !draws_water() || !m_pipelines->scene_copy.exists()) {
        return false;
    }
    for (std::uint32_t index = 0; index < frame.water.size(); ++index) {
        const WaterSurface& surface = frame.water[index];
        // Sharp crests are up to half as high again.
        float high = 0.0f;
        for (const Vec4& wave : surface.waves) {
            high += std::max(wave.w, 0.0f) * 1.5f;
        }
        const Vec3 around{surface.half_size.x, high, surface.half_size.y};
        if (bounds == nullptr ||
            core::intersects(
                *bounds, core::transformed(surface.to_world, core::Aabb{around * -1.0f, around}))) {
            m_water_in_view.push_back(index);
        }
    }
    if (m_water_in_view.empty()) {
        return false;
    }
    if (!m_water_scene.exists()) {
        m_water_scene = make_target(m_hdr_size, k_history_format);
    }
    return m_water_scene.exists();
}

template <typename BindScene>
void ForwardRenderer::draw_water(rhi::CommandList& commands, const Frame& frame,
                                 BindScene&& bind_scene, FrameStats& stats) {
    DREAM_PROFILE_ZONE("Water");
    draw_screen(commands, m_pipelines->scene_copy.get(), m_water_scene.get(), m_hdr_size,
                [&] { commands.bind_texture(m_hdr_color.get()); });
    commands.begin_render_pass(rhi::RenderTargets{.color = m_hdr_color.get(),
                                                  .depth = m_hdr_depth.get(),
                                                  .clear_color = std::nullopt,
                                                  .clear_depth = std::nullopt});
    bind_scene();
    commands.bind_pipeline(m_fog_in_frame ? m_pipelines->water_fog.get()
                                          : m_pipelines->water.get());
    commands.bind_texture(m_water_scene.get());
    commands.bind_vertex_buffer(m_water_grid.get());
    commands.bind_index_buffer(m_water_grid_indices.get(), rhi::IndexFormat::UInt32);
    const float turn = m_settings.temporal
                           ? static_cast<float>(m_frame_number % k_jitter_cycle) * 0.61803399f
                           : 0.0f;
    for (const std::uint32_t index : m_water_in_view) {
        const WaterSurface& surface = frame.water[index];
        const std::array<Vec4, 4>& columns = surface.to_world.columns;
        const WaterUniforms uniforms{
            .middle = {columns[3].x, columns[3].y, columns[3].z, surface.round ? 1.0f : 0.0f},
            .axis = {columns[0].x, columns[0].z, surface.half_size.x, surface.half_size.y},
            .color = extend(surface.color, std::max(surface.clarity, 0.01f)),
            .surface = {surface.roughness, surface.refraction, surface.foam, surface.ripples},
            .drift = {surface.drift[0].x, surface.drift[0].y, surface.drift[1].x,
                      surface.drift[1].y},
            .forward = {m_screen.forward.x, m_screen.forward.y, m_screen.forward.z,
                        m_settings.water_reflections ? m_settings.reflection_distance * 2.0f
                                                     : 0.0f},
            .screen = {static_cast<float>(m_hdr_size.width), static_cast<float>(m_hdr_size.height),
                       turn - std::floor(turn), 0.0f},
            .waves = surface.waves};
        commands.set_draw_uniforms(std::as_bytes(std::span(&uniforms, 1)));
        commands.draw_indexed(m_water_grid_count);
        ++stats.draws;
        ++stats.water;
    }
}

void ForwardRenderer::draw_prepass(rhi::CommandList& commands, const Frame& frame,
                                   FrameUniforms uniforms, const core::Frustum* bounds) {
    const View& plain = *frame.view;
    const Mat4& drawn = uniforms.view_projection;
    const Mat4 clip_to_world = core::inverse(drawn).value_or(Mat4{});
    const Vec4 middle = clip_to_world * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    const Vec3 forward =
        core::normalized(Vec3{middle.x, middle.y, middle.z} * (1.0f / middle.w) - plain.eye);

    // Where the camera is somewhere else at once, as after a cut, what it saw before is of no use.
    if (m_last_camera.has_value() &&
        (core::length(m_last_camera->eye - plain.eye) > k_jump_meters ||
         core::dot(m_last_camera->forward, forward) < 0.5f)) {
        m_last_camera.reset();
        m_history_usable = false;
        m_bounce_history_usable = false;
        m_last_frame_usable = false;
    }
    const Mat4 last =
        m_last_camera.has_value() ? m_last_camera->view_projection : plain.view_projection;
    m_last_camera = LastCamera{plain.view_projection, plain.eye, forward};

    place_screen(plain, drawn, last);
    uniforms.cascades[0] = plain.view_projection;
    uniforms.cascades[1] = last;
    uniforms.cascades[2].columns[0].x =
        static_cast<float>(joint_rows(m_settings.max_skinned_joints) * k_light_texture_width);
    {
        DREAM_PROFILE_ZONE("First pass");
        commands.begin_render_pass(
            rhi::RenderTargets{.color = m_motion.get(),
                               .depth = m_hdr_depth.get(),
                               .clear_color = rhi::ClearColor{k_no_motion, 0.0f, 0.0f, 0.0f}});
        commands.bind_pipeline(m_pipelines->prepass.forward.one_sided.get());
        commands.set_uniforms(std::as_bytes(std::span(&uniforms, 1)));
        if (m_joint_rows_used > 0) {
            commands.bind_texture(k_light_slot, m_light_texture.get());
        }
        FrameStats counted_later;
        draw_meshes(commands, frame.meshes, Pass::Prepass, bounds, counted_later);
        draw_meshes(commands, frame.meshes, Pass::PrepassMasked, bounds, counted_later);
        draw_crowds(commands, frame, Pass::Prepass, 0, counted_later);
        draw_crowds(commands, frame, Pass::PrepassMasked, 0, counted_later);
        commands.end_render_pass();
    }
    if (m_occlusion.exists()) {
        DREAM_PROFILE_ZONE("Ambient occlusion");
        draw_screen(commands, m_pipelines->occlusion.get(), m_half_occlusion.get(),
                    {(m_hdr_size.width + 1) / 2, (m_hdr_size.height + 1) / 2},
                    [&] { commands.bind_texture(k_motion_slot, m_motion.get()); });
        draw_screen(commands, m_pipelines->occlusion_blur.get(), m_occlusion.get(), m_hdr_size,
                    [&] { commands.bind_texture(m_half_occlusion.get()); });
    }
}

bool ForwardRenderer::make_fog_boxes() {
    if (m_fog_failed || !m_pipelines->fog_light.exists() || !m_pipelines->fog_sum.exists()) {
        return false;
    }
    if (!m_fog_sum.exists()) {
        m_fog_sum = make_target(k_fog_boxes_size, k_fog_format);
        for (OwnedTexture& light : m_fog_light) {
            light = make_target(k_fog_boxes_size, k_fog_format);
        }
        m_fog_failed = !m_fog_sum.exists() || !m_fog_light[0].exists() || !m_fog_light[1].exists();
        m_last_fog.reset();
    }
    return !m_fog_failed;
}

void ForwardRenderer::draw_fog(rhi::CommandList& commands, const Frame& frame,
                               FrameUniforms uniforms, bool shadow_map) {
    DREAM_PROFILE_ZONE("Light in the fog");
    const View& view = *frame.view;
    const Fog& fog = *frame.fog;
    const Mat4 clip_to_world = core::inverse(view.view_projection).value_or(Mat4{});
    const Vec4 middle = clip_to_world * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    const Vec3 forward =
        core::normalized(Vec3{middle.x, middle.y, middle.z} * (1.0f / middle.w) - view.eye);

    // Where the camera was elsewhere at once, or the boxes were of other sizes, what they held is
    // of no use.
    const bool follows = m_last_fog.has_value() && m_last_fog->frame + 1 == m_frame_number &&
                         m_last_fog->reach == uniforms.view_or_fog[3].z &&
                         core::length(m_last_fog->camera.eye - view.eye) < k_jump_meters &&
                         core::dot(m_last_fog->camera.forward, forward) > 0.5f;
    const auto place = static_cast<std::uint32_t>(m_frame_number % k_jitter_cycle);
    FogUniforms boxes{
        .clip_to_world = clip_to_world,
        .world_to_last = follows ? m_last_fog->camera.view_projection : view.view_projection,
        .forward = extend(forward, uniforms.view_or_fog[3].z),
        .place = follows ? Vec4{halton(place, 2) - 0.5f, halton(place, 3) - 0.5f,
                                halton(place, 5) - 0.5f, k_fog_kept}
                         : Vec4{},
        .scattering =
            Vec4{std::max(fog.scattering, 0.0f), std::clamp(fog.forwardness, -0.95f, 0.95f),
                 m_light_texture.exists() && fog.scattering > 0.0f ? 1.0f : 0.0f, 0.0f},
        .drift = fog_drift(fog.drift, fog.patch_size, frame.material_time),
        .gathers = Vec4{std::clamp(fog.patchiness, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f},
        .patches = {}};
    boxes.gathers.y = static_cast<float>(place_fog_patches(frame, boxes.patches));
    m_last_fog = LastFog{.camera = {view.view_projection, view.eye, forward},
                         .reach = uniforms.view_or_fog[3].z,
                         .frame = m_frame_number};
    // One sample of each shadow: the frames add up to many.
    uniforms.direction_to_light.w = 1.0f + 16.0f;

    const auto draw = [&](rhi::PipelineHandle pipeline, rhi::TextureHandle target,
                          rhi::TextureHandle read, bool lit) {
        commands.begin_render_pass(
            rhi::RenderTargets{.color = target, .clear_depth = std::nullopt});
        commands.bind_pipeline(pipeline);
        commands.set_uniforms(std::as_bytes(std::span(&uniforms, 1)));
        commands.set_draw_uniforms(std::as_bytes(std::span(&boxes, 1)));
        if (read.is_valid()) {
            commands.bind_texture(k_fog_slot, read);
        }
        if (lit) {
            if (shadow_map) {
                commands.bind_texture(rhi::k_shadow_slot, m_shadow_map.get());
            }
            if (m_light_texture.exists()) {
                commands.bind_texture(k_light_slot, m_light_texture.get());
            }
            if (m_patterns.exists()) {
                commands.bind_texture(k_pattern_slot, m_patterns.get());
            }
        }
        commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                               static_cast<std::uint32_t>(k_screen_triangle.size()));
        commands.end_render_pass();
    };
    const std::size_t older = m_newest_fog;
    m_newest_fog = 1 - older;
    draw(m_pipelines->fog_light.get(), m_fog_light[m_newest_fog].get(),
         follows ? m_fog_light[older].get() : rhi::TextureHandle{}, true);
    draw(m_pipelines->fog_sum.get(), m_fog_sum.get(), m_fog_light[m_newest_fog].get(), false);
}

bool ForwardRenderer::prepare_decals(const Frame& frame) {
    m_decal_instances.clear();
    m_decal_runs.clear();
    if (frame.decals.empty() || m_decals_failed || !m_pipelines->decal_color.exists() ||
        !m_pipelines->decal_surface.exists()) {
        return false;
    }
    DREAM_PROFILE_ZONE("Prepare decals");
    const core::Frustum bounds = core::frustum_from(frame.view->view_projection);
    const core::Aabb cube{Vec3{-0.5f, -0.5f, -0.5f}, Vec3{0.5f, 0.5f, 0.5f}};
    const auto rows = [](const Mat4& matrix) {
        const std::array<Vec4, 4>& columns = matrix.columns;
        return std::array<Vec4, 3>{Vec4{columns[0].x, columns[1].x, columns[2].x, columns[3].x},
                                   Vec4{columns[0].y, columns[1].y, columns[2].y, columns[3].y},
                                   Vec4{columns[0].z, columns[1].z, columns[2].z, columns[3].z}};
    };
    for (const Decal& decal : frame.decals) {
        const std::optional<Mat4> to_box = core::inverse(decal.box);
        if (!to_box.has_value() || !(decal.color.w > 0.0f) ||
            !core::intersects(bounds, core::transformed(decal.box, cube))) {
            continue;
        }
        if (m_decal_instances.size() == k_max_decals) {
            if (!m_warned_decals) {
                DREAM_LOG_WARNING("More than {} decals are in view, so the last aren't drawn",
                                  k_max_decals);
                m_warned_decals = true;
            }
            break;
        }
        if (m_decal_runs.empty() || m_decal_runs.back().texture != decal.texture ||
            m_decal_runs.back().normal_texture != decal.normal_texture) {
            m_decal_runs.push_back(DecalRun{.texture = decal.texture,
                                            .normal_texture = decal.normal_texture,
                                            .first = m_decal_instances.size()});
        }
        ++m_decal_runs.back().count;
        // From a fifth nearer to facing it, it starts to fade.
        const float gone = std::cos(std::clamp(decal.fade_angle, 0.01f, 1.57f));
        m_decal_instances.push_back(
            DecalInstance{.to_world = rows(decal.box),
                          .to_box = rows(*to_box),
                          .color = decal.color,
                          .look = Vec4{std::clamp(decal.roughness, 0.0f, 1.0f),
                                       decal.normal_texture.is_valid() ? decal.normal_scale : 0.0f,
                                       gone, gone + (1.0f - gone) * 0.2f}});
    }
    if (m_decal_instances.empty()) {
        return false;
    }
    if (!m_decal_color.exists() || !m_decal_surface.exists()) {
        m_decal_color = make_target(m_hdr_size, k_decal_format);
        m_decal_surface = make_target(m_hdr_size, k_decal_format);
        if (!m_decal_color.exists() || !m_decal_surface.exists()) {
            m_decals_failed = true;
            return false;
        }
    }
    return true;
}

void ForwardRenderer::draw_decals(rhi::CommandList& commands, const Mat4& view_projection) {
    DREAM_PROFILE_ZONE("Decals");
    for (const auto& [pipeline, target] :
         {std::pair{m_pipelines->decal_color.get(), m_decal_color.get()},
          std::pair{m_pipelines->decal_surface.get(), m_decal_surface.get()}}) {
        commands.begin_render_pass(
            rhi::RenderTargets{.color = target,
                               .clear_color = rhi::ClearColor{0.0f, 0.0f, 0.0f, 0.0f},
                               .clear_depth = std::nullopt});
        commands.bind_pipeline(pipeline);
        commands.set_uniforms(std::as_bytes(std::span(&m_screen, 1)));
        commands.push_constants(std::as_bytes(std::span(&view_projection, 1)));
        commands.bind_texture(rhi::k_depth_read_slot, m_hdr_depth.get());
        commands.bind_texture(k_screen_slot, m_motion.get());
        commands.bind_vertex_buffer(m_box_corners.get());
        commands.bind_index_buffer(m_box_indices.get(), rhi::IndexFormat::UInt32);
        for (const DecalRun& run : m_decal_runs) {
            commands.bind_texture(run.texture);
            commands.bind_texture(k_normal_slot, run.normal_texture.is_valid()
                                                     ? run.normal_texture
                                                     : m_flat_normal.get());
            if (!commands.bind_instances(
                    std::as_bytes(std::span(m_decal_instances).subspan(run.first, run.count)))) {
                break;
            }
            commands.draw_indexed_instanced(0, static_cast<std::uint32_t>(k_box_indices.size()),
                                            static_cast<std::uint32_t>(run.count));
        }
        commands.end_render_pass();
    }
}

std::optional<std::uint32_t> ForwardRenderer::pattern_place(rhi::TextureHandle picture) {
    if (m_patterns_failed || !m_pipelines->light_pattern.exists()) {
        return std::nullopt;
    }
    if (!m_patterns.exists()) {
        m_patterns =
            make_target({k_patterns_across * k_pattern_size, k_patterns_across * k_pattern_size},
                        k_pattern_format);
        m_patterns_fresh = true;
        if (!m_patterns.exists()) {
            m_patterns_failed = true;
            return std::nullopt;
        }
    }
    auto found = std::ranges::find(m_pattern_places, picture, &Pattern::picture);
    if (found == m_pattern_places.end()) {
        // The place used longest ago, unless a light of this frame has it.
        found = std::ranges::min_element(m_pattern_places, {}, &Pattern::last_used);
        if (found->last_used == m_frame_number) {
            if (!m_warned_patterns) {
                DREAM_LOG_WARNING(
                    "More than {} pictures for lights to shine through are in use, so "
                    "some lights shine without",
                    k_max_patterns);
                m_warned_patterns = true;
            }
            return std::nullopt;
        }
        *found = Pattern{.picture = picture};
    }
    found->last_used = m_frame_number;
    return static_cast<std::uint32_t>(found - m_pattern_places.begin());
}

void ForwardRenderer::draw_patterns(rhi::CommandList& commands) {
    const auto wanted = [this](const Pattern& pattern) {
        return pattern.last_used == m_frame_number && !pattern.copied;
    };
    if (!m_patterns.exists() || std::ranges::none_of(m_pattern_places, wanted)) {
        return;
    }
    commands.begin_render_pass(rhi::RenderTargets{
        .color = m_patterns.get(),
        .clear_color = m_patterns_fresh ? std::optional(rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f})
                                        : std::nullopt,
        .clear_depth = std::nullopt});
    m_patterns_fresh = false;
    commands.bind_pipeline(m_pipelines->light_pattern.get());
    constexpr float k_share = 1.0f / static_cast<float>(k_patterns_across);
    for (std::uint32_t index = 0; index < k_max_patterns; ++index) {
        Pattern& pattern = m_pattern_places[index];
        if (!wanted(pattern)) {
            continue;
        }
        const std::uint32_t across = index % k_patterns_across;
        const std::uint32_t down = index / k_patterns_across;
        const Vec4 place{static_cast<float>(across) * k_share, static_cast<float>(down) * k_share,
                         k_share, k_share};
        commands.set_scissor(
            rhi::ScissorRect{.x = static_cast<std::int32_t>(across * k_pattern_size),
                             .y = static_cast<std::int32_t>(down * k_pattern_size),
                             .width = k_pattern_size,
                             .height = k_pattern_size});
        commands.push_constants(std::as_bytes(std::span(&place, 1)));
        commands.bind_texture(pattern.picture);
        commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                               static_cast<std::uint32_t>(k_screen_triangle.size()));
        pattern.copied = true;
    }
    commands.end_render_pass();
}

rhi::TextureHandle ForwardRenderer::draw_temporal(rhi::CommandList& commands) {
    if (!m_history[0].exists() || !m_motion.exists()) {
        return m_hdr_color.get();
    }
    DREAM_PROFILE_ZONE("Temporal anti-aliasing");
    const std::size_t older = m_newest_history;
    m_newest_history = 1 - older;
    m_screen.temporal.x = m_history_usable ? 1.0f : 0.0f;
    draw_screen(commands, m_pipelines->temporal.get(), m_history[m_newest_history].get(),
                m_hdr_size, [&] {
                    commands.bind_texture(m_hdr_color.get());
                    commands.bind_texture(k_motion_slot, m_motion.get());
                    if (m_history_usable) {
                        commands.bind_texture(k_screen_slot, m_history[older].get());
                    }
                });
    m_history_usable = true;
    return m_history[m_newest_history].get();
}

rhi::TextureHandle ForwardRenderer::add_up(rhi::CommandList& commands, const Frame& given,
                                           bool prepass) {
    if (!m_adds_up || !prepass || !m_motion.exists()) {
        return {};
    }
    DREAM_PROFILE_ZONE("Upscaling");
    const rhi::TextureHandle made =
        m_upscaler->add_up(commands,
                           upscaler::Scene{.color = m_hdr_color.get(),
                                           .depth = m_hdr_depth.get(),
                                           .motion = m_motion.get(),
                                           .size = m_hdr_size,
                                           .jitter = jitter(given.size),
                                           .clip_to_last = m_screen.clip_to_last,
                                           .z_near = given.view->z_near,
                                           .z_far = given.view->z_far,
                                           .starts_over = !m_history_usable},
                           given.size);
    m_history_usable = made.is_valid();
    if (!made.is_valid()) {
        // The next frames have the renderer's own anti-aliasing, and are upscaled without adding
        // up.
        m_add_up_failed = given.size;
    }
    return made;
}

FrameStats ForwardRenderer::render_scene(rhi::CommandList& commands, const Frame& given) {
    FrameStats stats;

    // Without a 3D view, as in a 2D game, the window is cleared and drawn into directly, so the
    // clear color isn't tone-mapped.
    const bool hdr = m_settings.hdr_format.has_value() && m_pipelines->tone_map.exists() &&
                     given.view.has_value();
    if (hdr) {
        const auto scaled = [&](std::uint32_t pixels) {
            return std::max(static_cast<std::uint32_t>(
                                std::lround(static_cast<float>(pixels) * m_settings.render_scale)),
                            std::min(pixels, 1u));
        };
        const platform::SurfaceSize scene_size{scaled(given.size.width), scaled(given.size.height)};
        const bool adds_up = m_upscaler != nullptr && m_settings.temporal && m_prepass_always &&
                             scene_size != given.size && given.size != m_add_up_failed &&
                             m_upscaler->adds_up_frames();
        if (adds_up != m_adds_up) {
            m_adds_up = adds_up;
            // Made again, with the textures for temporal anti-aliasing or without.
            m_hdr_size = {};
        }
        fit_hdr_targets(scene_size);
    }
    // forward_hd's first pass, whose depth the scene's pipelines are made to draw against.
    ++m_frame_number;
    const bool can_prepass = m_prepass && hdr && m_hdr_color.exists() && m_motion.exists();
    const bool decals = can_prepass && prepare_decals(given);
    const bool prepass = can_prepass && (m_prepass_always || decals);
    m_fog_boxes_in_frame = k_hd && m_fog_in_frame && hdr && m_hdr_color.exists() &&
                           m_settings.volumetric_fog && needs_fog_boxes(given) && make_fog_boxes();
    stats.decals = decals ? static_cast<std::uint32_t>(m_decal_instances.size()) : 0;
    if (!prepass) {
        m_last_camera.reset();
        m_last_frame_usable = false;
        m_history_usable = false;
        m_bounce_history_usable = false;
        m_last_scene_view.reset();
    }
    // The scene is drawn as its camera moved a little sees it, and what is measured against other
    // frames, as the camera itself does.
    std::optional<Frame> moved;
    if (prepass) {
        moved = given;
        moved->view = scene_view(given);
    }
    const Frame& frame = moved.has_value() ? *moved : given;

    m_material_clock = material_clock(frame);
    m_material_bytes_used = 0;
    rhi::ClearColor clear_color = frame.clear_color;
    // The frame's uniforms, which every pass reads, or nothing without a camera.
    std::optional<FrameUniforms> uniforms;
    bool shadows = false;
    std::array<core::Frustum, k_max_cascades> cascade_bounds{};
    if (frame.view.has_value()) {
        const View& camera = *frame.view;
        FrameUniforms values{
            .view_projection = camera.view_projection,
            // The last is how much coarser to read textures, as a level of detail: finer, where
            // more pixels are made of the scene's than are drawn (ADR 0203).
            .camera_position =
                extend(camera.eye, m_adds_up ? std::log2(static_cast<float>(m_hdr_size.width) /
                                                         static_cast<float>(given.size.width))
                                             : 0.0f),
            .direction_to_light = Vec4{0.0f, 1.0f, 0.0f, 0.0f},
            .light_color_and_ambient = Vec4{0.0f, 0.0f, 0.0f, 0.2f},
            .view_or_fog = {},
            .cascades = {},
            .cascade_far = Vec4{},
            .cascade_normal_offset = Vec4{},
            .shadow_settings = Vec4{},
            .camera_forward = Vec4{},
            .environment = Vec4{},
        };
        if (frame.environment.has_value() && frame.environment->radiance.is_valid()) {
            const Environment& environment = *frame.environment;
            values.environment =
                Vec4{std::max(environment.intensity, 1e-6f),
                     static_cast<float>(std::max(environment.levels, 2u) - 1),
                     std::cos(environment.rotation), std::sin(environment.rotation)};
        }
        if (frame.sun.has_value()) {
            const Sunlight& sun = *frame.sun;
            values.direction_to_light = extend(core::normalized(-sun.direction), 0.0f);
            values.light_color_and_ambient = extend(sun.color * sun.intensity, sun.ambient);
            shadows = sun.casts_shadows && m_shadow_map.exists() && m_pipelines->shadow.exists();
            if (shadows) {
                fit_cascades(values, *given.view, sun.direction, m_settings, cascade_bounds);
            }
        }
        if (m_shadow_map.exists()) {
            // The map's texel size and its cascades' size, which spot lights' shadows read too.
            const ShadowAtlas atlas = shadow_atlas(m_settings);
            values.shadow_settings.y = 1.0f / static_cast<float>(atlas.width());
            // How many samples a pixel takes of a spot or point light's shadow (ADR 0062) and of
            // the sun's, in the sun's direction's spare component: the lights' count and 16 times
            // the sun's (ADR 0076, 0077).
            values.direction_to_light.w = static_cast<float>(
                m_settings.light_shadow_samples + 16 * m_settings.sun_shadow_samples);
            values.shadow_settings.z = static_cast<float>(atlas.cascade_size);
            values.shadow_settings.w = 1.0f / static_cast<float>(atlas.height());
        }
        if (prepass && m_occlusion.exists()) {
            // hd_forward.slang reads the ambient occlusion (ADR 0163).
            values.direction_to_light.w += 256.0f;
        }
        if (decals) {
            values.direction_to_light.w += 512.0f;
        }
        if (m_fog_in_frame) {
            values.view_or_fog = fog_uniforms(*frame.fog, camera, frame.sun.has_value());
            clear_color = fogged_background(clear_color, values.view_or_fog);
            if (m_fog_boxes_in_frame) {
                values.view_or_fog[3].z = std::clamp(frame.fog->reach, 1.0f, 1000.0f);
            }
        }
        uniforms = values;
    }
    const auto uniform_bytes = [&] { return std::as_bytes(std::span(&*uniforms, 1)); };

    // Each part's box moved into the world once, for culling against the camera and every
    // cascade, and for choosing its version.
    const bool culling = m_settings.culling && frame.view.has_value();
    std::optional<core::Frustum> camera_bounds;
    if (frame.view.has_value()) {
        DREAM_PROFILE_ZONE("Prepare parts");
        m_eye = frame.view->eye;
        m_seen = core::frustum_from(frame.view->view_projection);
        m_cluster_draws = 0;
        prepare_meshes(frame, culling || m_settings.lod_error > 0.0f);
        if (culling) {
            camera_bounds = core::frustum_from(frame.view->view_projection);
        }
    }
    m_rays_in_frame = false;
    m_bounces_in_frame = false;
    if (prepass) {
        prepare_rays(commands, frame, stats);
    }
    if (m_bounces_in_frame) {
        uniforms->direction_to_light.w += 2048.0f;
    }
    if (m_rays_in_frame) {
        // The lit shaders read what rays found beside the ambient occlusion.
        uniforms->direction_to_light.w += m_occlusion.exists() ? 1024.0f : 1024.0f + 256.0f;
    }
    // Before any pass, as textures are only updated between them.
    m_shadow_views.clear();
    if (frame.view.has_value() && m_light_texture.exists()) {
        DREAM_PROFILE_ZONE("Prepare lights");
        prepare_lights(frame, stats);
        commands.update_texture(
            m_light_texture.get(), 0,
            std::as_bytes(std::span(m_light_data).first(std::size_t{m_light_rows_used} *
                                                        k_light_texture_width)));
        if constexpr (k_hd) {
            upload_rooms(commands);
            draw_patterns(commands);
        }
    }
    // The frame's poses, once for every pass that draws them. Without a view nothing 3D is drawn.
    if (!frame.view.has_value()) {
        m_joint_start.assign(frame.meshes.size(), -1.0f);
        m_joint_rows_used = 0;
    } else {
        DREAM_PROFILE_ZONE("Prepare joints");
        prepare_joints(frame.meshes);
        if (m_joint_rows_used > 0) {
            commands.update_texture(
                m_light_texture.get(), k_light_texture_height,
                std::as_bytes(std::span(m_light_data).subspan(
                    k_first_joint_texel, std::size_t{m_joint_rows_used} * k_light_texture_width)));
        }
    }

    if (prepass) {
        prepare_motion(commands, given);
    }

    const bool light_shadows = !m_shadow_views.empty() && m_shadow_map.exists() &&
                               m_pipelines->shadow.exists() && uniforms.has_value();
    m_light_shadows_in_frame = light_shadows;
    // Where rays find the sun's shadows, only what they don't say anything about reads its map:
    // fog, water and what blends over the scene.
    const bool sun_map =
        shadows && (!m_rays_in_frame || m_fog_boxes_in_frame || !frame.water.empty() ||
                    std::ranges::any_of(frame.meshes, [](const MeshDraw& mesh) {
                        return mesh.material.alpha_mode == AlphaMode::Blend;
                    }));
    // Without keeping shadows, or the first time, the whole map is cleared and drawn. Otherwise it
    // keeps what it holds, and only the squares drawn again are cleared first (ADR 0061). On
    // phones, a frame that draws the sun's cascades anyway clears and draws the whole map too.
    const bool whole_map = !m_settings.shadow_cache || m_shadow_map_fresh ||
                           !m_pipelines->shadow_clear.exists() ||
                           (sun_map && !m_settings.keep_beside_cascades);
    const bool redraws_lights =
        light_shadows && std::ranges::any_of(m_shadow_views, &ShadowView::redraw);
    if (light_shadows && !whole_map) {
        stats.shadow_views_kept = static_cast<std::uint32_t>(
            std::ranges::count(m_shadow_views, false, &ShadowView::redraw));
    }
    if constexpr (k_hd) {
        if (uniforms.has_value()) {
            prepare_crowds(commands, frame,
                           std::span<const core::Frustum>(cascade_bounds)
                               .first(shadows ? m_settings.shadow_cascades : 0),
                           whole_map || m_rays_in_frame, prepass, stats);
        }
    }
    // What rays don't hit, for the same lights, into a map of its own (ADR 0201).
    const bool leftovers = m_rays_in_frame && has_leftovers(frame) && make_leftover_map();
    if (sun_map || redraws_lights || leftovers || (m_rays_in_frame && m_shadow_map_fresh)) {
        // Each cascade, then each view of a spot or point light drawn again, into its own part of
        // the map, kept there by a scissor. Parts nothing is drawn into hold the far plane: lit.
        DREAM_PROFILE_ZONE("Shadow map");
        const auto begin_map = [&](rhi::TextureHandle map, bool whole) {
            commands.begin_render_pass(rhi::RenderTargets{
                .depth = map, .clear_depth = whole ? std::optional(1.0f) : std::nullopt});
            // Skinned casters read their joints there.
            if (m_joint_rows_used > 0) {
                commands.bind_texture(k_light_slot, m_light_texture.get());
            }
        };
        begin_map(m_shadow_map.get(), whole_map);
        const auto clear_square = [&](const rhi::ScissorRect& square) {
            commands.set_scissor(square);
            if (!whole_map) {
                commands.bind_pipeline(m_pipelines->shadow_clear.get());
                commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                                       static_cast<std::uint32_t>(k_screen_triangle.size()));
            }
        };
        const ShadowAtlas atlas = shadow_atlas(m_settings);
        FrameUniforms caster_uniforms = *uniforms;
        const auto draw_casters = [&](const Mat4& into_map, const core::Frustum* bounds,
                                      std::uint32_t view, FrameStats& counted, bool unhit) {
            caster_uniforms.view_or_fog = into_map.columns;
            commands.bind_pipeline(m_pipelines->shadow.get());
            commands.set_uniforms(std::as_bytes(std::span(&caster_uniforms, 1)));
            draw_meshes(commands, frame.meshes, Pass::Shadow, bounds, counted, unhit);
            draw_crowds(commands, frame, Pass::Shadow, view, counted);
            // Cut-out casters, which need their base color's alpha.
            commands.bind_pipeline(m_pipelines->shadow_masked.get());
            commands.set_uniforms(std::as_bytes(std::span(&caster_uniforms, 1)));
            draw_meshes(commands, frame.meshes, Pass::ShadowMasked, bounds, counted, unhit);
            draw_crowds(commands, frame, Pass::ShadowMasked, view, counted);
        };
        for (std::uint32_t cascade = 0; sun_map && cascade < m_settings.shadow_cascades;
             ++cascade) {
            clear_square(atlas.cascade(cascade));
            draw_casters(uniforms->cascades[cascade], culling ? &cascade_bounds[cascade] : nullptr,
                         1 + cascade, stats, false);
        }
        if (light_shadows) {
            for (std::uint32_t index = 0; index < m_shadow_views.size(); ++index) {
                const ShadowView& view = m_shadow_views[index];
                if (!view.redraw && !whole_map) {
                    continue;
                }
                clear_square(view.square);
                const core::Frustum seen = core::frustum_from(view.view_projection);
                draw_casters(view.in_atlas, culling ? &seen : nullptr, 1 + k_max_cascades + index,
                             stats, false);
            }
        }
        commands.end_render_pass();
        m_shadow_map_fresh = false;
        if (leftovers) {
            begin_map(m_leftover_map.get(), true);
            FrameStats counted_before;
            for (std::uint32_t cascade = 0; shadows && cascade < m_settings.shadow_cascades;
                 ++cascade) {
                commands.set_scissor(atlas.cascade(cascade));
                draw_casters(uniforms->cascades[cascade],
                             culling ? &cascade_bounds[cascade] : nullptr, 1 + cascade,
                             counted_before, true);
            }
            for (const RayLamp& lamp : m_ray_lamps) {
                for (std::uint32_t at = 0; at < lamp.views; ++at) {
                    const std::uint32_t index = lamp.first_view + at;
                    const ShadowView& view = m_shadow_views[index];
                    commands.set_scissor(view.square);
                    const core::Frustum seen = core::frustum_from(view.view_projection);
                    draw_casters(view.in_atlas, culling ? &seen : nullptr,
                                 1 + k_max_cascades + index, counted_before, true);
                }
            }
            commands.end_render_pass();
        }
    }

    // Soft particles read the scene's depth, so they are drawn after its pass, in one of their own.
    const bool soft_particles = hdr && m_hdr_color.exists() && m_hdr_depth.exists() &&
                                m_settings.soft_particles > 0.0f &&
                                m_pipelines->particles_soft.exists() && !frame.particles.empty();
    const auto bind_lit_scene = [&] {
        bind(commands, m_pipelines->lit.forward.one_sided.get());
        commands.set_uniforms(uniform_bytes());
        if (uniforms->environment.x > 0.0f) {
            commands.bind_texture(k_environment_slot, frame.environment->radiance);
        }
        if (shadows || light_shadows) {
            commands.bind_texture(rhi::k_shadow_slot, m_shadow_map.get());
        }
        if (m_rays_in_frame) {
            commands.bind_texture(k_screen_slot, m_ray_light.get());
        } else if (prepass && m_occlusion.exists()) {
            commands.bind_texture(k_screen_slot, m_occlusion.get());
        }
        if (decals) {
            commands.bind_texture(k_decal_color_slot, m_decal_color.get());
            commands.bind_texture(k_decal_surface_slot, m_decal_surface.get());
        }
        if (m_patterns.exists()) {
            commands.bind_texture(k_pattern_slot, m_patterns.get());
        }
        if (m_fog_boxes_in_frame) {
            commands.bind_texture(k_fog_slot, m_fog_sum.get());
        }
        if (stats.baked_rooms > 0) {
            commands.bind_texture(k_room_slot, m_room_light.get());
        }
        if (m_last_scene.exists() && m_last_scene_view.has_value()) {
            commands.bind_texture(k_last_scene_slot, m_last_scene.get());
        }
        // Without a lights' texture the slot keeps its default, which reads as no lights.
        if (m_light_texture.exists()) {
            commands.bind_texture(k_light_slot, m_light_texture.get());
        }
    };
    const core::Frustum* const bounds = camera_bounds ? &*camera_bounds : nullptr;
    const bool water =
        k_hd && hdr && m_hdr_color.exists() && uniforms.has_value() && prepare_water(frame, bounds);
    const auto draw_solid_scene = [&] {
        if (!uniforms.has_value()) {
            return;
        }
        bind_lit_scene();
        if (m_bounces_in_frame) {
            commands.bind_texture(k_last_scene_slot, m_bounces.get());
        }
        // Opaque, then cut-out, then blended over both. Each pass binds its own pipelines.
        draw_meshes(commands, frame.meshes, Pass::Opaque, bounds, stats);
        draw_meshes(commands, frame.meshes, Pass::Masked, bounds, stats);
        draw_crowds(commands, frame, Pass::Opaque, 0, stats);
        draw_crowds(commands, frame, Pass::Masked, 0, stats);
        if (m_bounces_in_frame) {
            // What blends over the scene looks through the last one, if there is one.
            commands.bind_texture(k_last_scene_slot, m_last_scene_view.has_value()
                                                         ? m_last_scene.get()
                                                         : rhi::TextureHandle{});
        }
        // The environment where no opaque surface is, before what blends over it.
        if (draw_sky(commands, frame, uniform_bytes())) {
            commands.set_uniforms(uniform_bytes());
        }
    };
    const auto draw_blended_scene = [&] {
        if (!uniforms.has_value()) {
            return;
        }
        draw_meshes(commands, frame.meshes, Pass::Blend, bounds, stats);
        if (soft_particles) {
            // The particles come after, in a pass of their own.
            draw_trails(commands, frame, stats);
        } else {
            draw_particles(commands, frame, stats);
            draw_trails(commands, frame, stats);
        }
    };
    // What goes over the finished scene, into the window's pass: the sprites, lines and interface.
    const auto draw_overlays = [&](FrameStats& counted) {
        if (hdr && m_hdr_color.exists() && uniforms.has_value()) {
            // A pass starts without the scene's uniforms on some backends, and the lines read
            // them. They are drawn over the finished picture, which stands still.
            uniforms->view_projection = given.view->view_projection;
            commands.set_uniforms(uniform_bytes());
        }
        if (frame.sprite_view.has_value()) {
            draw_sprites(commands, frame, counted);
        }
        if (uniforms.has_value()) {
            // The sprites' camera replaced the scene's.
            if (frame.sprite_view.has_value() && !frame.sprites.empty()) {
                commands.set_uniforms(uniform_bytes());
            }
            draw_lines(commands, frame.lines, counted);
        } else if (frame.sprite_view.has_value()) {
            // A 2D game's lines, such as Physics2D's, in its 2D camera's view.
            FrameUniforms flat{};
            flat.view_projection = *frame.sprite_view;
            commands.set_uniforms(std::as_bytes(std::span(&flat, 1)));
            draw_lines(commands, frame.lines, counted);
        }
        draw_ui(commands, frame, counted);
    };
    if (hdr && m_hdr_color.exists()) {
        // The scene in HDR, then tone-mapped onto the window, with the lines and interface over it.
        if (prepass) {
            draw_prepass(commands, given, *uniforms, camera_bounds ? &*camera_bounds : nullptr);
        }
        if (m_rays_in_frame) {
            draw_ray_shadows(commands, *uniforms, shadows, leftovers);
            stats.ray_lights = static_cast<std::uint32_t>(m_ray_lamps.size()) + (shadows ? 1u : 0u);
        }
        if (decals) {
            draw_decals(commands, uniforms->view_projection);
        }
        if (m_bounces_in_frame) {
            draw_bounces(commands, frame, *uniforms, decals);
            stats.ray_reflections = m_mirror.exists();
            stats.ray_light = m_bounce_light[0].exists();
        }
        if (m_fog_boxes_in_frame) {
            draw_fog(commands, given, *uniforms, shadows || light_shadows);
        }
        commands.begin_render_pass(
            rhi::RenderTargets{.color = m_hdr_color.get(),
                               .depth = m_hdr_depth.get(),
                               .clear_color = clear_color,
                               .clear_depth = prepass ? std::nullopt : std::optional(1.0f)});
        draw_solid_scene();
        if (water) {
            commands.end_render_pass();
            if (!prepass) {
                place_screen(*given.view, uniforms->view_projection, given.view->view_projection);
            }
            // Leaves its own pass begun, for what blends over the water too.
            draw_water(commands, frame, bind_lit_scene, stats);
        }
        draw_blended_scene();
        commands.end_render_pass();
        if (soft_particles) {
            commands.begin_render_pass(rhi::RenderTargets{.color = m_hdr_color.get(),
                                                          .clear_color = std::nullopt,
                                                          .clear_depth = std::nullopt});
            // A pass starts without the scene's uniforms on some backends.
            commands.set_uniforms(uniform_bytes());
            if (m_fog_boxes_in_frame) {
                commands.bind_texture(k_fog_slot, m_fog_sum.get());
            }
            draw_particles(commands, frame, stats, true);
            commands.end_render_pass();
        }
        const rhi::TextureHandle added = add_up(commands, given, prepass);
        const rhi::TextureHandle scene = added.is_valid() ? added
                                         : k_hd           ? draw_temporal(commands)
                                                          : m_hdr_color.get();
        if (prepass) {
            keep_scene(commands, scene, given.view->view_projection);
        }
        const bool bloom = m_settings.bloom && !m_bloom.empty() &&
                           m_pipelines->bloom_down.exists() && m_pipelines->bloom_up.exists();
        if (bloom) {
            draw_bloom(commands, scene);
        }

        // Draws the scene's colors as the window shows them, into the pass begun: the window's, the
        // upscaler's picture, or the frame that the generator reads.
        enum class Into : std::uint8_t { Window, Picture, Frame };
        const auto tone_map = [&](Into into) {
            const bool encoded = into == Into::Picture;
            DREAM_PROFILE_ZONE("Tone mapping");
            // The bloom's levels are added up, so its intensity is shared among them.
            const float glow = bloom ? m_settings.bloom_intensity /
                                           static_cast<float>(m_bloom.size())
                                     : 0.0f;
            const ToneMapConstants constants{
                .settings = Vec4{m_settings.exposure,
                                 m_settings.tone_mapping == ToneMapping::PbrNeutral ? 1.0f : 0.0f,
                                 glow, encoded ? 1.0f : 0.0f},
                .bloom_texel =
                    bloom ? Vec4{1.0f / static_cast<float>(m_bloom_sizes[0].width),
                                 1.0f / static_cast<float>(m_bloom_sizes[0].height), 0.0f, 0.0f}
                          : Vec4{}};
            if (encoded) {
                commands.bind_pipeline(m_pipelines->tone_map_picture.get());
            } else if (into == Into::Frame) {
                commands.bind_pipeline(m_pipelines->tone_map_frame.get());
            } else {
                bind(commands, m_pipelines->tone_map.get());
            }
            commands.bind_texture(1, scene);
            if (bloom) {
                commands.bind_texture(3, m_bloom[0].get());
            }
            if constexpr (k_hd) {
                const GradingConstants graded = grading_constants(constants, frame.grading);
                if (graded.gain_table.w > 0.0f) {
                    commands.bind_texture(k_screen_slot, frame.grading->table);
                }
                commands.push_constants(std::as_bytes(std::span(&graded, 1)));
            } else {
                commands.push_constants(std::as_bytes(std::span(&constants, 1)));
            }
            commands.draw_vertices(std::as_bytes(std::span(k_screen_triangle)),
                                   static_cast<std::uint32_t>(k_screen_triangle.size()));
        };
        if (added.is_valid()) {
            // As large as the window already.
            stats.upscaled = true;
        } else if (prepare_picture(given.size)) {
            commands.begin_render_pass(rhi::RenderTargets{.color = m_picture.get()});
            tone_map(Into::Picture);
            commands.end_render_pass();
            DREAM_PROFILE_ZONE("Upscaling");
            stats.upscaled = m_upscaler->upscale(
                commands, {.color = m_picture.get(), .size = m_picture_size}, given.size);
        }
        const auto draw_finished = [&](Into into) {
            if (stats.upscaled && !added.is_valid()) {
                m_upscaler->draw(commands, into == Into::Frame || m_filtering
                                               ? std::optional(k_filter_format)
                                               : std::nullopt);
            } else {
                tone_map(into);
            }
        };
        if (prepare_generated(given.size, prepass)) {
            DREAM_PROFILE_ZONE("Frame generation");
            m_newest_frame = 1 - m_newest_frame;
            commands.begin_render_pass(rhi::RenderTargets{.color = m_frames[m_newest_frame].get()});
            draw_finished(Into::Frame);
            commands.end_render_pass();
            stats.generated = m_generator->generate(
                commands, {.color = m_frames[m_newest_frame].get(),
                           .last_color = m_last_frame_usable ? m_frames[1 - m_newest_frame].get()
                                                             : rhi::TextureHandle{},
                           .size = given.size,
                           .depth = m_hdr_depth.get(),
                           .motion = m_motion.get(),
                           .scene_size = m_hdr_size,
                           .clip_to_last = m_screen.clip_to_last,
                           .z_near = given.view->z_near,
                           .z_far = given.view->z_far,
                           .starts_over = !m_last_frame_usable});
            m_last_frame_usable = true;
        }
        const auto draw_generated = [&] {
            m_generator->draw(commands,
                              m_filtering ? std::optional(k_filter_format) : std::nullopt);
        };
        if (stats.generated && !m_settings.only_generated) {
            // The picture made between the last frame and this one goes first, with the same lines
            // and interface over it, and isn't counted.
            FrameStats uncounted;
            begin_window_pass(commands, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f});
            draw_generated();
            draw_overlays(uncounted);
            end_window_pass(commands, frame);
            // Without a second picture, the frame itself is drawn over the first.
            stats.generated = commands.begin_second_picture();
        }
        begin_window_pass(commands, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f});
        if (stats.generated && m_settings.only_generated) {
            draw_generated();
        } else {
            draw_finished(Into::Window);
        }
    } else {
        begin_window_pass(commands, clear_color);
        draw_solid_scene();
        draw_blended_scene();
    }

    draw_overlays(stats);
    end_window_pass(commands, frame);
    DREAM_PROFILE_VALUE("Draw calls", stats.draws);
    DREAM_PROFILE_VALUE("Shadow casters", stats.shadow_casters);
    DREAM_PROFILE_VALUE("Culled parts", stats.culled);
    DREAM_PROFILE_VALUE("Culled shadow casters", stats.shadow_culled);
    DREAM_PROFILE_VALUE("Instanced draw calls", stats.draw_calls);
    DREAM_PROFILE_VALUE("Simplified parts", stats.simplified);
    DREAM_PROFILE_VALUE("Debug lines", stats.lines);
    DREAM_PROFILE_VALUE("UI draw commands", stats.ui_commands);
    DREAM_PROFILE_VALUE("Lights", stats.lights);
    return stats;
}

core::Result<std::unique_ptr<SceneRenderer>> create(const core::Config& config) {
    return std::unique_ptr<SceneRenderer>{std::make_unique<ForwardRenderer>(config)};
}

} // namespace

#if defined(DREAM_SPRITES_RENDERER)
[[nodiscard]] core::Result<void> register_renderer_sprites(core::ModuleRegistry& registry) {
#elif defined(DREAM_FORWARD_PLUS)
[[nodiscard]] core::Result<void> register_renderer_forward_plus(core::ModuleRegistry& registry) {
#elif defined(DREAM_FORWARD_HD)
[[nodiscard]] core::Result<void> register_renderer_forward_hd(core::ModuleRegistry& registry) {
#else
[[nodiscard]] core::Result<void> register_renderer_forward(core::ModuleRegistry& registry) {
#endif
    return registry.add(
        core::ModuleDescriptor<SceneRenderer>{.name = k_module_name, .create = &create});
}

} // namespace dream::modules
