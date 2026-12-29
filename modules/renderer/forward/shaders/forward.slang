// The renderer's standard opaque surface, in glTF's metallic-roughness model (ADR 0033): one
// directional light, which the shadow map can hide, point and spot lights, their shadows from the
// same map (ADR 0059, 0060), and even ambient light from every side. A
// material has a base color, metallic and roughness, a normal map, ambient occlusion and emitted
// light, each a factor times a texture. Output is linear, into the HDR target or the window.
//
// The same code is forward_masked.slang's, with DREAM_ALPHA_MASK defined, for materials whose
// alpha cuts holes in them (ADR 0034); only the masked files have a discard, which can stop phone
// GPUs from testing depth before shading, so opaque parts are drawn without it. The _skinned
// files define DREAM_SKINNED, for parts that a skeleton moves (ADR 0036), and the _light_shadows
// files DREAM_LIGHT_SHADOWS, to read spot and point lights' shadows (ADR 0063). The _fog files define
// DREAM_FOG, for scenes with fog (ADR 0146), whose code slows every pixel even where there is none.
// The 'forward_hd' renderer's hd_ files define DREAM_HD, to read how much of the surroundings' light
// reaches each pixel, drawn before this pass (ADR 0163).
//
// The build also compiles these files once for each of the game's material shaders (ADR 0143), with
// DREAM_MATERIAL defined: material_surface.slang then includes the game's file, and its functions
// are called here at three points. material_shadow.slang adds DREAM_MATERIAL_SHADOW, for the same
// surface drawn into the shadow map. Without DREAM_MATERIAL, nothing here changes.
//
// Every shader uses the same bindings, for both graphics APIs (ADR 0013): the uniform block is
// binding 0 / register b0, the base color texture is binding 1 / registers t0 and s0. The shadow
// map is texture slot 2: binding 3 / registers t2 and s2 (ADR 0027). The material's other textures
// are slots 3 to 6. Vertex inputs are declared in location order, the model's first, then each
// instance's (ADR 0032).

struct FrameUniforms {
    float4x4 view_projection;
    float4 camera_position;
    // w: how many samples a pixel takes of a spot or point light's shadow (ADR 0062, 0076).
    float4 direction_to_light;
    float4 light_color_and_ambient;
    // The cascade or light's view the shadow pass draws, which only a material shader's shadow reads
    // here (ADR 0029). In the other passes, the scene's fog: see fog.slang.
    float4x4 light_view_projection;
    // From world space to each cascade's part of the shadow map, in its clip space: four columns
    // per cascade. Not an array of matrices, which Adreno drivers read wrongly from uniform blocks.
    float4 cascade_columns[16];
    // How far from the camera each cascade reaches, along its view.
    float4 cascade_far;
    // How far to move a surface along its normal before looking it up, per cascade, in world units.
    float4 cascade_normal_offset;
    // x: how many cascades, 0 without the sun's shadows. y and w: one texel of the shadow map,
    // across and down, in texture coordinates. z: each cascade's size, in texels.
    float4 shadow_settings;
    float4 camera_forward;
    // The environment (ADR 0040). x: its intensity, 0 without one, when the sun's flat ambient
    // light is used. y: its last level, the matte one. z and w: its rotation's cosine and sine.
    float4 environment;
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);

[[vk::binding(1, 0)]]
Sampler2D base_color_texture;

[[vk::binding(3, 0)]]
Sampler2DShadow shadow_map : register(t2) : register(s2);

// Linear data. A missing one reads as white, except the normal map, which reads as flat.
[[vk::binding(4, 0)]]
Sampler2D normal_texture : register(t3) : register(s3);
[[vk::binding(5, 0)]]
Sampler2D metallic_roughness_texture : register(t4) : register(s4);
[[vk::binding(6, 0)]]
Sampler2D occlusion_texture : register(t5) : register(s5);
// sRGB colors, like the base color.
[[vk::binding(7, 0)]]
Sampler2D emissive_texture : register(t6) : register(s6);

// Point and spot lights and their clusters, as forward_renderer.cpp lays them out (ADR 0037), read
// texel by texel, so without a sampler. Texture slot 1: binding 2 / register t1.
[[vk::binding(2, 0)]]
Texture2D<float4> light_data : register(t1);
static const int k_light_texture_width = 256;
#define DREAM_LIGHT_DATA 1

#if defined(DREAM_HD)
// How much of the light from all around reaches each pixel, the scene's size. Texture slot 8.
[[vk::binding(14, 0)]]
Texture2D<float4> ambient_occlusion : register(t12);
#endif

static const float k_pi = 3.14159265;

#include "environment.slang"

#if defined(DREAM_FOG)
#include "fog.slang"
#endif

#if defined(DREAM_SKINNED)
#include "skinning.slang"
#endif

#if defined(DREAM_MATERIAL)
#include "material_surface.slang"
#endif

// Which of a material's textures and emission a part has, as forward_renderer.cpp's
// MaterialFeature bits. What a part doesn't have isn't read, which saves texture reads on phones.
// Every pixel of one draw takes the same branches.
static const uint k_feature_normal_map = 1;
static const uint k_feature_metallic_roughness_map = 2;
static const uint k_feature_occlusion_map = 4;
static const uint k_feature_emission = 8;
// Both faces are drawn, and the back ones are lit as the front ones turned around.
static const uint k_feature_double_sided = 16;
// Blended over the scene: the output is premultiplied by its alpha.
static const uint k_feature_blend = 32;

struct VertexInput {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD0;
    // xyz along the texture's +U, w which way the bitangent points. Zero without tangents.
    [[vk::location(3)]] float4 tangent : TANGENT;
    // Each instance's: the columns of its model matrix and of its normals' matrix, and its
    // material's factors.
    [[vk::location(4)]] float4 model_x : MODEL0;
    [[vk::location(5)]] float4 model_y : MODEL1;
    [[vk::location(6)]] float4 model_z : MODEL2;
    [[vk::location(7)]] float4 model_w : MODEL3;
    [[vk::location(8)]] float4 normal_x : NORMALS0;
    [[vk::location(9)]] float4 normal_y : NORMALS1;
    [[vk::location(10)]] float4 normal_z : NORMALS2;
    [[vk::location(11)]] float4 base_color : COLOR0;
    // Metallic, roughness, normal scale, occlusion strength.
    [[vk::location(12)]] float4 material : MATERIAL0;
    // The emissive color, and in w which textures and emission to read, as k_feature_ bits.
    [[vk::location(13)]] float4 emissive : EMISSIVE0;
#if defined(DREAM_SKINNED)
    // The vertex's joints and their weights, after the instance's inputs.
    [[vk::location(14)]] float4 joints : JOINTS0;
    [[vk::location(15)]] float4 weights : WEIGHTS0;
#elif defined(DREAM_MATERIAL)
    // The model's vertex color, in the bytes that a skinned part's joints take.
    [[vk::location(14)]] float4 vertex_color : COLOR1;
#endif
};

struct VertexOutput {
    float4 position : SV_Position;
    float3 world_position : POSITION;
    float3 world_normal : NORMAL;
    float4 world_tangent : TANGENT;
    float2 uv : TEXCOORD0;
    nointerpolation float4 base_color : COLOR0;
    nointerpolation float4 material : MATERIAL0;
    nointerpolation float4 emissive : EMISSIVE0;
    nointerpolation float alpha_cutoff : CUTOFF0;
#if defined(DREAM_MATERIAL)
    float4 vertex_color : COLOR1;
    nointerpolation float4 entity_values : ENTITY0;
    float3 model_position : POSITION1;
#endif
};

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    float3 p = input.position;
    float3 n = input.normal;
    float3 t = input.tangent.xyz;
#if defined(DREAM_SKINNED)
    // Into the model's space by the posed joints, before the instance's own transform.
    skin(input.model_x.w, input.joints, input.weights, p, n, t);
#endif
#if defined(DREAM_MATERIAL)
    game::MaterialVertex vertex;
    vertex.position = p;
    vertex.normal = n;
    vertex.tangent = t;
    vertex.uv = input.uv;
#if defined(DREAM_SKINNED)
    vertex.color = float4(1.0, 1.0, 1.0, 1.0);
#else
    vertex.color = input.vertex_color;
#endif
    vertex.origin = input.model_w.xyz;
    vertex.world_position = input.model_x.xyz * p.x + input.model_y.xyz * p.y +
                            input.model_z.xyz * p.z + input.model_w.xyz;
    // The normals' matrix is the model's inverse, transposed, so its columns are the inverse's rows.
    vertex.to_model = float3x3(input.normal_x.xyz, input.normal_y.xyz, input.normal_z.xyz);
    // The entity's own numbers ride in the columns' otherwise unused w (ADR 0156).
    vertex.entity_values = float2(input.normal_y.w, input.normal_z.w);
    vertex.more_entity_values = float2(input.model_y.w, input.model_z.w);
    game::Material.move_vertex(vertex);
    p = vertex.position;
    n = vertex.normal;
    t = vertex.tangent;
#endif
    // The first three columns' w hold other things: where a skinned part's joints start, and two of
    // the entity's own numbers (ADR 0156).
    const float4 world = float4(input.model_x.xyz * p.x + input.model_y.xyz * p.y +
                                    input.model_z.xyz * p.z + input.model_w.xyz,
                                1.0);

    VertexOutput output;
#if defined(DREAM_MATERIAL_SHADOW)
    output.position = mul(frame.light_view_projection, world);
#else
    output.position = mul(frame.view_projection, world);
#if defined(DREAM_HD)
    // This pass draws again what hd_prepass.slang left the depth of. A few of the smallest steps
    // nearer, so that all of it passes, also where a compiler rounds the two passes' sums
    // differently. It writes its own depth, so of surfaces in one place the first drawn stays, as
    // without a first pass.
    output.position.z -= 4e-7 * output.position.w;
#endif
#endif
    output.world_position = world.xyz;
    output.world_normal = input.normal_x.xyz * n.x + input.normal_y.xyz * n.y +
                          input.normal_z.xyz * n.z;
    // Tangents move with the surface, so they take the model matrix itself. A mirroring matrix
    // turns the bitangent around too.
    const float3 tangent = input.model_x.xyz * t.x + input.model_y.xyz * t.y +
                           input.model_z.xyz * t.z;
    const float mirrored =
        dot(cross(input.model_x.xyz, input.model_y.xyz), input.model_z.xyz) < 0.0 ? -1.0 : 1.0;
    output.world_tangent = float4(tangent, input.tangent.w * mirrored);
#if defined(DREAM_MATERIAL)
    output.uv = vertex.uv;
#else
    output.uv = input.uv;
#endif
    output.base_color = input.base_color;
    output.material = input.material;
    output.emissive = input.emissive;
    // The instance's alpha cutoff rides in the normals' first column, which is otherwise unused.
    output.alpha_cutoff = input.normal_x.w;
#if defined(DREAM_MATERIAL)
    output.vertex_color = vertex.color;
    output.entity_values = float4(vertex.entity_values, vertex.more_entity_values);
    output.model_position = input.position;
#endif
    return output;
}

// Whether the shadow sampler compares only the nearest texel, for the shader to filter (ADR 0081):
// a specialization constant the Vulkan device sets where the GPU filters no depth format, as
// Xclipse GPUs don't, fixed when the pipeline is made, so GPUs that filter compile the gather
// away; on a Mali GPU, merely carrying it cost about half again a frame's time. OpenGL and OpenGL
// ES, cross-compiled from SPIR-V, keep its default, as do Direct3D and Metal.
#if DREAM_SPIRV
[[vk::constant_id(0)]]
const bool k_shadows_unfiltered = false;
#else
static const bool k_shadows_unfiltered = false;
#endif

// One filtered comparison of the shadow map at `at`: the four texels around it compared and blended
// by how near each is. Where the device compares only the nearest texel, the four are gathered and
// blended here (ADR 0081).
float compare_shadow(float2 at, float reference) {
    if (!k_shadows_unfiltered) {
        return shadow_map.SampleCmpLevelZero(at, reference);
    }
    const float2 texels = at / frame.shadow_settings.yw - 0.5;
    const float2 base = floor(texels);
    const float2 along = texels - base;
    // At the corner the four texels share: x and y are the lower row, left and right; z and w
    // the upper, right and left.
    const float4 lit = shadow_map.GatherCmp((base + 1.0) * frame.shadow_settings.yw, reference);
    return lerp(lerp(lit.w, lit.z, along.x), lerp(lit.x, lit.y, along.x), along.y);
}

// How much light reaches a point by one square of the shadow map, whose top left is `corner`
// texels in and which is `size` texels across, from `samples` filtered comparisons around `uv`,
// staying inside the square: 9, a texel apart; 4, half a texel apart, each a 2x2 comparison of its
// own, so they cover as much; or 1 (ADR 0062). 1 lit, 0 in shadow, and between at the edges.
float filtered_shadow(float2 uv, float reference, float2 corner, float size, int samples) {
    const float2 texel = frame.shadow_settings.yw;
    const float2 low = corner * texel + texel * 1.5;
    const float2 high = (corner + size) * texel - texel * 1.5;
    if (samples >= 9) {
        float lit = 0.0;
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                const float2 at = clamp(uv + float2(x, y) * texel, low, high);
                lit += compare_shadow(at, reference);
            }
        }
        return lit / 9.0;
    }
    if (samples >= 4) {
        float lit = 0.0;
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                const float2 at = clamp(uv + (float2(x, y) - 0.5) * texel, low, high);
                lit += compare_shadow(at, reference);
            }
        }
        return lit * 0.25;
    }
    return compare_shadow(clamp(uv, low, high), reference);
}

// How many filtered samples a pixel takes of the sun's shadow or of a spot or point light's: 9, 4
// or 1, kept in the sun's direction's spare component, the lights' count and 16 times the sun's
// (ADR 0062, 0077).
int shadow_samples(bool lights) {
    const int both = int(frame.direction_to_light.w + 0.5);
#if defined(DREAM_HD)
    // Above both is whether there is ambient occlusion to read.
    return lights ? both % 16 : (both / 16) % 16;
#else
    return lights ? both % 16 : both / 16;
#endif
}

// How much of the sun reaches a point by one cascade's part of the shadow map. The cascades lie
// side by side at its top left, two across and then two down.
float cascade_light(int cascade, float3 world_position, float3 normal) {
    // Moved a little along the normal, which keeps lit surfaces from shadowing themselves.
    const float3 moved = world_position + normal * frame.cascade_normal_offset[cascade];
    const int column = cascade * 4;
    const float4 clip = frame.cascade_columns[column] * moved.x +
                        frame.cascade_columns[column + 1] * moved.y +
                        frame.cascade_columns[column + 2] * moved.z + frame.cascade_columns[column + 3];
    // Clip space has +Y up and depth from 0 to 1, and a texture's first row is its top.
    const float3 position = clip.xyz / clip.w;
    const float2 uv = float2(position.x * 0.5 + 0.5, 0.5 - position.y * 0.5);
    if (position.z > 1.0) {
        return 1.0;
    }
    const float size = frame.shadow_settings.z;
    const float2 corner = float2(float(cascade % 2), float(cascade / 2)) * size;
    return filtered_shadow(uv, position.z - 0.0005, corner, size, shadow_samples(false));
}

// How much of the sun reaches a point: 1 lit, 0 in shadow, and between at the edges, in the nearest
// cascade that covers it, giving way to the next near the cascade's end. Past the last cascade, and
// without shadows, everything is lit. `pixel` is the point's on screen.
float sunlight(float3 world_position, float3 normal, float2 pixel) {
    const int count = int(frame.shadow_settings.x + 0.5);
    if (count == 0) {
        return 1.0;
    }
    const float depth = dot(world_position - frame.camera_position.xyz, frame.camera_forward.xyz);
    int cascade = -1;
    for (int index = 3; index >= 0; --index) {
        if (index < count && depth < frame.cascade_far[index]) {
            cascade = index;
        }
    }
    if (cascade < 0) {
        return 1.0;
    }
    // Over the last part of its range, each cascade gives way to the next, and the last to full
    // sunlight, so no line shows where one ends. camera_forward.w is how much of the range that is.
    // A pixel there reads one or the other, more often the next the further in it is, by a fixed
    // pattern across the screen: on a Mali GPU, reading both, and blending, cost every pixel more
    // than the step it smooths shows (ADR 0077).
    const float far = frame.cascade_far[cascade];
    const float near = cascade > 0 ? frame.cascade_far[cascade - 1] : 0.0;
    const float band = (far - near) * frame.camera_forward.w;
    int chosen = cascade;
    if (band > 0.0 && depth >= far - band) {
        // Interleaved gradient noise: thresholds that differ from each pixel to its neighbors.
        const float threshold =
            frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
        if (threshold < saturate((depth - (far - band)) / band)) {
            chosen = cascade + 1;
        }
    }
    if (chosen >= count) {
        return 1.0;
    }
    return cascade_light(chosen, world_position, normal);
}

bool has_feature(VertexOutput input, uint feature) {
    return (uint(input.emissive.w + 0.5) & feature) != 0;
}

// The surface's normal: the normal map's, turned from the tangent space at this point into the
// world. Without a tangent there, the normal map can't be placed, and the mesh's normal is kept.
float3 surface_normal(VertexOutput input, float3 geometric) {
    const float4 tangent = input.world_tangent;
    if (!has_feature(input, k_feature_normal_map) || dot(tangent.xyz, tangent.xyz) < 1e-12) {
        return geometric;
    }
    // Made square to the normal again, since both were blended across the triangle.
    const float3 t = normalize(tangent.xyz - geometric * dot(geometric, tangent.xyz));
    const float3 b = cross(geometric, t) * (tangent.w < 0.0 ? -1.0 : 1.0);
    float3 mapped = normal_texture.Sample(input.uv).xyz * 2.0 - 1.0;
    mapped.xy *= input.material.z;
    return normalize(t * mapped.x + b * mapped.y + geometric * mapped.z);
}

// Light computed at lower precision, which a Mali GPU does twice as fast in half the registers
// (ADR 0078): kept under a half's largest value, which a light right against a surface can pass.
half3 relaxed(float3 value) {
    return half3(min(value, 60000.0));
}

// GGX, the spread of the surface's microscopic facets, with alpha = roughness squared.
float distribution(float n_dot_h, float alpha) {
    const float alpha2 = alpha * alpha;
    const float d = n_dot_h * n_dot_h * (alpha2 - 1.0) + 1.0;
    return alpha2 / (k_pi * d * d);
}

// How much of the facets the light and the eye both see: Smith's height-correlated GGX term,
// already divided by 4 n.l n.v, in Hammon's approximation, which needs no square roots.
float visibility(float n_dot_v, float n_dot_l, float alpha) {
    return 0.5 / max(lerp(2.0 * n_dot_l * n_dot_v, n_dot_l + n_dot_v, alpha), 1e-5);
}

half3 fresnel(half3 f0, half cosine) {
    const half x = half(1.0) - cosine;
    const half x2 = x * x;
    return f0 + (half(1.0) - f0) * (x2 * x2 * x);
}

// How much ambient light a surface reflects as specular, averaged over every direction it comes
// from: Karis's fit for mobile, standing in for a lookup table.
half3 ambient_specular(half3 f0, float roughness, float n_dot_v) {
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4(1.0, 0.0425, 1.04, -0.04);
    const float4 r = roughness * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28 * n_dot_v)) * r.x + r.y;
    const float2 scale_bias = float2(-1.04, 1.04) * a004 + r.zw;
    return f0 * half(scale_bias.x) + half(scale_bias.y);
}

float4 light_texel(int index) {
    return light_data.Load(int3(index % k_light_texture_width, index / k_light_texture_width, 0));
}

// How much of a spot or point light reaches a point by its shadow (ADR 0059, 0060). The view of
// it is worked out here from the light, as the renderer made it to draw the map: a square
// perspective from the light along `forward`, `focal` across, from near its position out to its
// range (ADR 0076), which reads one texel instead of five; on a Mali GPU every texel read here
// costs every pixel. `square` is the light's square of the shadow map: for
// a spot its corner and size in texels; for a point light, where its six squares start, one along
// each of +X, -X, +Y, -Y, +Z and -Z, of which the one the point lies along is read: their number
// among the map's point light squares, the top of their rows, and their size. `distance` is the
// point's from the light, and `offset` how far to move it along its normal for each meter.
float light_shadow(float4 square, bool point_light, float3 spot_direction, float4 position_range,
                   float3 world_position, float3 normal, float distance, float offset) {
    const float3 moved = world_position + normal * (offset * distance);
    const float3 away = moved - position_range.xyz;
    const float size = square.z;
    float3 forward = spot_direction;
    float2 corner = square.xy;
    if (point_light) {
        const float3 extent = abs(away);
        int face;
        if (extent.x >= extent.y && extent.x >= extent.z) {
            face = away.x >= 0.0 ? 0 : 1;
            forward = float3(away.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
        } else if (extent.y >= extent.z) {
            face = away.y >= 0.0 ? 2 : 3;
            forward = float3(0.0, away.y >= 0.0 ? 1.0 : -1.0, 0.0);
        } else {
            face = away.z >= 0.0 ? 4 : 5;
            forward = float3(0.0, 0.0, away.z >= 0.0 ? 1.0 : -1.0);
        }
        // The squares fill the map's rows from the left, as many to a row as fit across it.
        const int across = max(int(1.0 / (frame.shadow_settings.y * size) + 0.5), 1);
        const int index = int(square.x + 0.5) + face;
        corner = float2(float(index % across) * size, square.y + float(index / across) * size);
    }
    const float depth = dot(forward, away);
    if (depth <= 0.0) {
        return 1.0;
    }
    // As core::look_at and core::perspective make the view, which the map is drawn with.
    const float3 up = abs(forward.y) > 0.99 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    const float3 right = normalize(cross(forward, up));
    const float3 view_up = cross(right, forward);
    const float far = max(position_range.w, 0.2);
    const float near = clamp(far * 0.005, 0.02, 0.1);
    const float2 across_view = float2(dot(right, away), dot(view_up, away)) * (square.w / depth);
    const float reference = far * (depth - near) / ((far - near) * depth);
    // Clip space has +Y up, and a texture's first row is its top.
    const float2 in_square = float2(across_view.x * 0.5 + 0.5, 0.5 - across_view.y * 0.5);
    const float2 uv = (corner + in_square * size) * frame.shadow_settings.yw;
    return filtered_shadow(uv, reference - 0.00002, corner, size,
                           shadow_samples(true));
}

// Adds the point and spot lights of the pixel's cluster: the box of the screen it is in, at its
// depth. Their light falls off with the square of the distance, smoothly to nothing at their
// range, and a spot's across the edge of its cone; lights that cast shadows are hidden by them.
// `geometric` is the mesh's normal, which shadow lookups move along.
void add_lights(float3 world_position, half3 normal, float3 geometric, half3 to_camera,
                half n_dot_v, half3 f0, half3 diffuse_color, float alpha,
                inout half3 diffuse_light, inout half3 specular_light) {
    const float4 counts = light_texel(0);
    if (counts.x < 0.5) {
        return;
    }
    const float4 setup = light_texel(1);
    const float3 forward = light_texel(2).xyz;
    const int tiles_x = int(counts.y + 0.5);
    const int tiles_y = int(counts.z + 0.5);
    const int slices = int(counts.w + 0.5);

    // The cluster, found as the renderer filled them: by the point's place on screen, which every
    // graphics API agrees on, and its depth along the camera's view.
    const float4 clip = mul(frame.view_projection, float4(world_position, 1.0));
    const float2 ndc = clip.xy / max(clip.w, 1e-5);
    const int x = clamp(int((ndc.x * 0.5 + 0.5) * float(tiles_x)), 0, tiles_x - 1);
    const int y = clamp(int((ndc.y * 0.5 + 0.5) * float(tiles_y)), 0, tiles_y - 1);
    const float depth = dot(world_position - frame.camera_position.xyz, forward);
    const int z = clamp(int(log(max(depth, setup.x) / setup.x) * setup.y), 0, slices - 1);
    const int cluster = (z * tiles_y + y) * tiles_x + x;
    const float4 entry = light_texel(int(setup.z + 0.5) + cluster / 2);
    const float2 list = (cluster % 2) == 0 ? entry.xy : entry.zw;
    const int first = int(list.x + 0.5);
    const int count = int(list.y + 0.5);
    const int index_start = int(setup.w + 0.5);

    for (int item = 0; item < count; ++item) {
        const int slot = first + item;
        const float4 packed = light_texel(index_start + slot / 4);
        // Picked out by branches rather than `packed[slot % 4]`: a Mali GPU's compiler copies a
        // vector indexed by a variable to memory, and the loads cost more than the rest (ADR 0076).
        const int lane = slot % 4;
        const float2 pair = lane < 2 ? packed.xy : packed.zw;
        const int light = int(((lane % 2) == 0 ? pair.x : pair.y) + 0.5);
        const int base = 3 + light * 5;
        const float4 position_range = light_texel(base);
        const float4 color_type = light_texel(base + 1);

        const float3 offset = position_range.xyz - world_position;
        const float distance2 = dot(offset, offset);
        const float range = position_range.w;
        if (distance2 >= range * range) {
            continue;
        }
        const float3 direction = offset * rsqrt(max(distance2, 1e-8));
        const half3 to_light = half3(direction);
        const half n_dot_l = saturate(dot(normal, to_light));
        if (n_dot_l <= half(0.0)) {
            continue;
        }
        const float ratio = distance2 / (range * range);
        const float window = saturate(1.0 - ratio * ratio);
        float falloff = window * window / max(distance2, 1e-4);
        // A spot's inner angle's cosine, 1 if the light casts a shadow, and its normal offset.
        const float4 inner_shadow = light_texel(base + 3);
        const bool spot = color_type.w > 0.5;
        float3 spot_direction = float3(0.0, 0.0, 0.0);
        if (spot) {
            const float4 direction_outer = light_texel(base + 2);
            spot_direction = direction_outer.xyz;
            // The cone's edge spans a small range of cosines near 1, finer than a half's steps
            // there: 32-bit, or it speckles where the GPU computes halves in 16 bits.
            falloff *= smoothstep(direction_outer.w, inner_shadow.x,
                                  dot(-direction, direction_outer.xyz));
        }
#if defined(DREAM_LIGHT_SHADOWS)
        // Only in the _light_shadows files' shaders: on a Mali GPU, this code makes the shader
        // slower for every pixel, even where no light casts a shadow (ADR 0063).
        if (inner_shadow.y > 0.5 && falloff > 0.0) {
            falloff *= light_shadow(light_texel(base + 4), !spot, spot_direction, position_range,
                                    world_position, geometric, sqrt(distance2), inner_shadow.z);
        }
#endif

        // A shiny surface's highlight peaks over a small range of n.h near 1, finer than a half's
        // steps there: 32-bit, as the cone's edge.
        const float3 halfway = normalize(direction + float3(to_camera));
        const float n_dot_h = saturate(dot(float3(normal), halfway));
        const half3 f = fresnel(f0, half(saturate(dot(direction, halfway))));
        const float brdf = distribution(n_dot_h, alpha) *
                           visibility(float(n_dot_v), float(n_dot_l), alpha) * k_pi;
        const half3 lit = relaxed(color_type.rgb * (float(n_dot_l) * falloff));
        diffuse_light += diffuse_color * (half(1.0) - f) * lit;
        specular_light += relaxed(brdf * float3(f * lit));
    }
}

#if defined(DREAM_HD)
// How much of the surroundings' light reaches the pixel. What is blended over the scene isn't in the
// image, which has what is behind it, so it gets all of it.
float screen_occlusion(VertexOutput input) {
    if (frame.direction_to_light.w < 255.5 || has_feature(input, k_feature_blend)) {
        return 1.0;
    }
    return ambient_occlusion.Load(int3(int2(input.position.xy), 0)).r;
}

// The same for matte light, some of which bright surfaces bounce back in: Jimenez and others' fit.
float3 bounced(float occlusion, float3 color) {
    const float3 a = 2.0404 * color - 0.3324;
    const float3 b = -4.7951 * color + 0.6417;
    const float3 c = 2.7552 * color + 0.6903;
    return max(float3(occlusion, occlusion, occlusion),
               ((occlusion * a + b) * occlusion + c) * occlusion);
}

// The same for reflections, which come from fewer directions the smoother the surface: Lagarde's.
float reflected_occlusion(float occlusion, float n_dot_v, float roughness) {
    return saturate(pow(n_dot_v + occlusion, exp2(-16.0 * roughness - 1.0)) - 1.0 + occlusion);
}
#endif

#if defined(DREAM_MATERIAL)
// What a game's `surface` is told of the pixel (ADR 0143).
game::MaterialPixel material_pixel(VertexOutput input, float3 geometric, float3 to_camera) {
    game::MaterialPixel pixel;
    pixel.uv = input.uv;
    pixel.position = input.world_position;
    pixel.normal = geometric;
    pixel.tangent = float3(0.0, 0.0, 0.0);
    pixel.bitangent = float3(0.0, 0.0, 0.0);
    const float4 tangent = input.world_tangent;
    if (dot(tangent.xyz, tangent.xyz) >= 1e-12) {
        // Placed as surface_normal places the normal map, then turned around with a back face.
        const float3 front = normalize(input.world_normal);
        const float side = dot(front, geometric) < 0.0 ? -1.0 : 1.0;
        const float3 t = normalize(tangent.xyz - front * dot(front, tangent.xyz));
        pixel.tangent = t * side;
        pixel.bitangent = cross(front, t) * (tangent.w < 0.0 ? -side : side);
    }
    pixel.to_camera = to_camera;
    pixel.color = input.vertex_color;
    pixel.entity_values = input.entity_values.xy;
    pixel.more_entity_values = input.entity_values.zw;
    pixel.model_position = input.model_position;
    return pixel;
}
#endif

#if defined(DREAM_MATERIAL_SHADOW)
// The shadow map leaves out the pixels a cut-out material does, by the alpha the game's `surface`
// gives them. Opaque parts have no fragment shader in the shadow pass.
[shader("fragment")]
void fragment_main(VertexOutput input) {
    game::Surface surface;
    surface.base_color = base_color_texture.Sample(input.uv) * input.base_color;
    surface.metallic = saturate(input.material.x);
    surface.roughness = input.material.y;
    surface.occlusion = 1.0;
    surface.emissive = input.emissive.rgb;
    surface.normal = normalize(input.world_normal);
    surface.unlit = false;
    game::Material.surface(material_pixel(input, surface.normal, float3(0.0, 0.0, 0.0)), surface);
    if (surface.base_color.a < input.alpha_cutoff) {
        discard;
    }
}
#else
// Light's units: a white matte surface facing the sun reflects `light_color * intensity`, so the
// usual 1/pi of the diffuse term and the pi of the light's irradiance cancel out.
[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    float4 base_color = base_color_texture.Sample(input.uv) * input.base_color;
    // A game's `surface` can change the alpha, so its materials are cut out after it.
#if defined(DREAM_ALPHA_MASK) && !defined(DREAM_MATERIAL)
    if (base_color.a < input.alpha_cutoff) {
        discard;
    }
#endif
    // Real branches, not ?:, which may read both sides.
    float4 metallic_roughness = float4(1.0, 1.0, 1.0, 1.0);
    if (has_feature(input, k_feature_metallic_roughness_map)) {
        metallic_roughness = metallic_roughness_texture.Sample(input.uv);
    }
    float metallic = saturate(input.material.x * metallic_roughness.b);
    // Kept above zero, where the highlight would be a single point.
    float roughness = clamp(input.material.y * metallic_roughness.g, 0.045, 1.0);
    float alpha = roughness * roughness;
    float occlusion = 1.0;
    if (has_feature(input, k_feature_occlusion_map)) {
        occlusion += input.material.w * (occlusion_texture.Sample(input.uv).r - 1.0);
    }
    half3 emissive = half3(half(0.0));
    if (has_feature(input, k_feature_emission)) {
        emissive = relaxed(emissive_texture.Sample(input.uv).rgb * input.emissive.rgb);
    }

    const float3 to_camera = normalize(frame.camera_position.xyz - input.world_position);
    float3 geometric = normalize(input.world_normal);
    float3 normal = surface_normal(input, geometric);
    // The back face of a double-sided surface is lit as its front turned around. Which face is seen
    // is told by the normal, which holds on every graphics API, however each flips its images.
    if (has_feature(input, k_feature_double_sided) && dot(geometric, to_camera) < 0.0) {
        geometric = -geometric;
        normal = -normal;
    }
#if defined(DREAM_MATERIAL)
    game::Surface surface;
    surface.base_color = base_color;
    surface.metallic = metallic;
    surface.roughness = roughness;
    surface.occlusion = occlusion;
    surface.emissive = float3(emissive);
    surface.normal = normal;
    surface.unlit = false;
    const game::MaterialPixel pixel = material_pixel(input, geometric, to_camera);
    game::Material.surface(pixel, surface);
#if defined(DREAM_ALPHA_MASK)
    if (surface.base_color.a < input.alpha_cutoff) {
        discard;
    }
#endif
    base_color = surface.base_color;
    metallic = saturate(surface.metallic);
    roughness = clamp(surface.roughness, 0.045, 1.0);
    alpha = roughness * roughness;
    occlusion = saturate(surface.occlusion);
    emissive = relaxed(surface.emissive);
    normal = normalize(surface.normal);
    if (surface.unlit) {
        const float shown = has_feature(input, k_feature_blend) ? base_color.a : 1.0;
        float3 plain = base_color.rgb * shown + surface.emissive;
        game::Material.finish(pixel, surface, plain);
#if defined(DREAM_FOG)
        plain = fogged(half3(plain), shown, fog_before(input.world_position));
#endif
        return float4(plain, shown);
    }
#endif
    const float3 to_light = frame.direction_to_light.xyz;
    const float n_dot_v = max(dot(normal, to_camera), 1e-4);

    // Dielectrics reflect 4% straight on; metals reflect their color and have no diffuse.
    // The surface's colors, and the light they reflect, at lower precision (ADR 0078).
    const half3 f0 = half3(lerp(float3(0.04, 0.04, 0.04), base_color.rgb, metallic));
    const half3 diffuse_color = half3(base_color.rgb * (1.0 - metallic));

    const float3 light = frame.light_color_and_ambient.rgb;
    const float ambient = frame.light_color_and_ambient.a;

    half3 diffuse_light = half3(half(0.0));
    half3 specular_light = half3(half(0.0));
    const float n_dot_l = saturate(dot(normal, to_light));
    // Faces turned from the light stay dark, however their normal map tilts them.
    if (n_dot_l > 0.0 && dot(geometric, to_light) > 0.0) {
        const float3 halfway = normalize(to_light + to_camera);
        const float n_dot_h = saturate(dot(normal, halfway));
        const half3 f = fresnel(f0, half(saturate(dot(to_light, halfway))));
        const float brdf =
            distribution(n_dot_h, alpha) * visibility(n_dot_v, n_dot_l, alpha) * k_pi;
        // The shadow lookup moves along the mesh's normal, not the mapped one.
        const half3 lit = relaxed(
            light * (n_dot_l * sunlight(input.world_position, geometric, input.position.xy)));
        diffuse_light = diffuse_color * (half(1.0) - f) * lit;
        specular_light = relaxed(brdf * float3(f * lit));
    }

    add_lights(input.world_position, half3(normal), geometric, half3(to_camera), half(n_dot_v),
               f0, diffuse_color, alpha, diffuse_light, specular_light);

#if defined(DREAM_HD)
    const half3 direct_diffuse = diffuse_light;
    const half3 direct_specular = specular_light;
#endif
    if (frame.environment.x > 0.0) {
        // Light from the surroundings, which occlusion darkens: the matte level toward the normal,
        // and the reflection from the level for the surface's roughness.
        const float2 turn = frame.environment.zw;
        const float last = frame.environment.y;
        const float3 reflected = reflect(-to_camera, normal);
        const float3 received = environment_light(normal, turn, last);
        const float3 mirrored = environment_light(reflected, turn, roughness * (last - 1.0));
        const float strength = frame.environment.x * occlusion;
        diffuse_light += diffuse_color * relaxed(received * strength);
        specular_light += ambient_specular(f0, roughness, n_dot_v) * relaxed(mirrored * strength);
    } else {
        // Ambient light, the same from every side, which occlusion darkens.
        diffuse_light += diffuse_color * half(ambient * occlusion);
        specular_light += ambient_specular(f0, roughness, n_dot_v) * half(ambient * occlusion);
    }

#if defined(DREAM_HD)
    // Only the light from all around is kept out: the sun and lamps have shadows of their own.
    const float screened = screen_occlusion(input);
    diffuse_light = direct_diffuse + (diffuse_light - direct_diffuse) *
                                         half3(bounced(screened, float3(diffuse_color)));
    specular_light = direct_specular + (specular_light - direct_specular) *
                                           half(reflected_occlusion(screened, n_dot_v, roughness));
#endif

    // A blended surface lets light through where it is transparent, so its diffuse light fades
    // with its alpha, but its reflections and emission don't, as on glass. The output is
    // premultiplied by that alpha.
    const float coverage = has_feature(input, k_feature_blend) ? base_color.a : 1.0;
#if defined(DREAM_MATERIAL)
    float3 color = float3(diffuse_light * half(coverage) + specular_light + emissive);
    game::Material.finish(pixel, surface, color);
#if defined(DREAM_FOG)
    color = fogged(half3(color), coverage, fog_before(input.world_position));
#endif
    return float4(color, coverage);
#elif defined(DREAM_FOG)
    const half3 color = diffuse_light * half(coverage) + specular_light + emissive;
    return float4(fogged(color, coverage, fog_before(input.world_position)), coverage);
#else
    return float4(float3(diffuse_light * half(coverage) + specular_light + emissive), coverage);
#endif
}
#endif
