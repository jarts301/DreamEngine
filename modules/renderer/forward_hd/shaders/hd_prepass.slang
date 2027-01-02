// The first pass over the scene's opaque and cut-out parts in the 'forward_hd' renderer (ADR 0163).
// It leaves their depth, which the lit pass then draws against, and in one target, where each pixel
// was on screen in the last frame and which way its surface faces:
//
//   x, y: from this pixel to where its surface was a frame ago, in texture coordinates, with
//         neither frame's jitter. 1000 where nothing was drawn, from the target's clear color.
//   z, w: the mesh's normal, on the side seen, folded into a square. 4 is added to z where decals
//         don't show (ADR 0165): on skinned parts, which would slide under them, and on others that
//         ask for none.
//
// The hd_prepass_masked file defines DREAM_ALPHA_MASK, for materials whose alpha cuts holes in
// them, and the _skinned files DREAM_SKINNED, as forward.slang's do. The build also compiles these
// files for each of the game's material shaders (ADR 0143), with DREAM_MATERIAL defined.

// forward.slang's block. This pass has no shadows to read, so the cascades' columns hold the
// cameras of this frame and the last instead.
struct FrameUniforms {
    float4x4 view_projection;
    float4 camera_position;
    float4 direction_to_light;
    float4 light_color_and_ambient;
    float4x4 light_view_projection;
    // 0 to 3: this frame's view-projection without its jitter, as columns. 4 to 7: the last frame's.
    // 8, x: how many texels after a part's joints its last frame's are.
    float4 cascade_columns[16];
    float4 cascade_far;
    float4 cascade_normal_offset;
    float4 shadow_settings;
    float4 camera_forward;
    float4 environment;
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);

[[vk::binding(1, 0)]]
Sampler2D base_color_texture;

#include "../../forward/shaders/exact.slang"
// Cut-out parts are cut here just as the lit pass cuts them.
#define DREAM_FINER_TEXTURES 1
#include "../../forward/shaders/textures.slang"

#if defined(DREAM_MATERIAL)
[[vk::binding(4, 0)]]
Sampler2D normal_texture : register(t3) : register(s3);
[[vk::binding(5, 0)]]
Sampler2D metallic_roughness_texture : register(t4) : register(s4);
[[vk::binding(6, 0)]]
Sampler2D occlusion_texture : register(t5) : register(s5);
[[vk::binding(7, 0)]]
Sampler2D emissive_texture : register(t6) : register(s6);
#include "../../forward/shaders/material_surface.slang"
#endif

#if defined(DREAM_SKINNED)
#include "../../forward/shaders/skinning.slang"
#endif

struct VertexInput {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD0;
    [[vk::location(3)]] float4 tangent : TANGENT;
    // Each instance's: the columns of its model matrix, the last with the base color's alpha in w,
    // or -1 less the alpha where decals don't show;
    // the rows of its last frame's, a 3x4 matrix; and the columns of its normals' matrix, with the
    // alpha cutoff in the first's w.
    [[vk::location(4)]] float4 model_x : MODEL0;
    [[vk::location(5)]] float4 model_y : MODEL1;
    [[vk::location(6)]] float4 model_z : MODEL2;
    [[vk::location(7)]] float4 model_w : MODEL3;
    [[vk::location(8)]] float4 last_x : LAST0;
    [[vk::location(9)]] float4 last_y : LAST1;
    [[vk::location(10)]] float4 last_z : LAST2;
    [[vk::location(11)]] float4 normal_x : NORMALS0;
    [[vk::location(12)]] float4 normal_y : NORMALS1;
    [[vk::location(13)]] float4 normal_z : NORMALS2;
#if defined(DREAM_SKINNED)
    [[vk::location(14)]] float4 joints : JOINTS0;
    [[vk::location(15)]] float4 weights : WEIGHTS0;
#elif defined(DREAM_MATERIAL)
    [[vk::location(14)]] float4 vertex_color : COLOR1;
#endif
};

struct VertexOutput {
    float4 position : SV_Position;
    float3 world_normal : NORMAL;
    float3 to_camera : TEXCOORD1;
    // Where the surface is, and was a frame ago, in clip space without jitter, less its depth.
    float3 now : TEXCOORD2;
    float3 before : TEXCOORD3;
    // 4 where decals don't show, and 0 where they do.
    nointerpolation float no_decals : DECALS0;
#if defined(DREAM_ALPHA_MASK)
    float2 uv : TEXCOORD0;
    nointerpolation float2 alpha_and_cutoff : CUTOFF0;
#if defined(DREAM_MATERIAL)
    float4 world_tangent : TANGENT;
    float3 world_position : POSITION;
    float4 vertex_color : COLOR1;
    nointerpolation float4 entity_values : ENTITY0;
    float3 model_position : POSITION1;
#endif
#endif
};

float3 through(int first, float3 world) {
    return (frame.cascade_columns[first] * world.x + frame.cascade_columns[first + 1] * world.y +
            frame.cascade_columns[first + 2] * world.z + frame.cascade_columns[first + 3])
        .xyw;
}

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    float3 p = input.position;
    float3 n = input.normal;
    float3 t = input.tangent.xyz;
    float3 last = input.position;
#if defined(DREAM_SKINNED)
    last = skin_position(input.model_x.w + frame.cascade_columns[8].x, input.joints, input.weights,
                         input.position);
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
    vertex.to_model = float3x3(input.normal_x.xyz, input.normal_y.xyz, input.normal_z.xyz);
    vertex.entity_values = float2(input.normal_y.w, input.normal_z.w);
    vertex.more_entity_values = float2(input.model_y.w, input.model_z.w);
    game::Material.move_vertex(vertex);
    // What the game's shader moved is taken to be moved as far a frame ago: how much farther isn't
    // known, and what sways moves little in a frame.
    last += vertex.position - p;
    p = vertex.position;
    n = vertex.normal;
    t = vertex.tangent;
#endif
    // The same sums as forward.slang's, so both passes find the same depth.
    EXACT const float4 world = float4(input.model_x.xyz * p.x + input.model_y.xyz * p.y +
                                          input.model_z.xyz * p.z + input.model_w.xyz,
                                      1.0);
    const float4 last_point = float4(last, 1.0);
    const float3 last_world = float3(dot(input.last_x, last_point), dot(input.last_y, last_point),
                                     dot(input.last_z, last_point));

    VertexOutput output;
    output.position = exact_position(frame.view_projection, world);
    output.world_normal = input.normal_x.xyz * n.x + input.normal_y.xyz * n.y +
                          input.normal_z.xyz * n.z;
    output.to_camera = frame.camera_position.xyz - world.xyz;
    output.now = through(0, world.xyz);
    output.before = through(4, last_world);
#if defined(DREAM_SKINNED)
    output.no_decals = 4.0;
#else
    output.no_decals = input.model_w.w < 0.0 ? 4.0 : 0.0;
#endif
#if defined(DREAM_ALPHA_MASK)
    output.uv = input.uv;
    output.alpha_and_cutoff =
        float2(input.model_w.w < 0.0 ? -1.0 - input.model_w.w : input.model_w.w, input.normal_x.w);
#if defined(DREAM_MATERIAL)
    output.uv = vertex.uv;
    const float3 tangent = input.model_x.xyz * t.x + input.model_y.xyz * t.y +
                           input.model_z.xyz * t.z;
    const float mirrored =
        dot(cross(input.model_x.xyz, input.model_y.xyz), input.model_z.xyz) < 0.0 ? -1.0 : 1.0;
    output.world_tangent = float4(tangent, input.tangent.w * mirrored);
    output.world_position = world.xyz;
    output.vertex_color = vertex.color;
    output.entity_values = float4(vertex.entity_values, vertex.more_entity_values);
    output.model_position = input.position;
#endif
#endif
    return output;
}

// A direction as a point of a square from -1 to 1: the octahedron around it, unfolded.
float2 folded(float3 n) {
    const float2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z >= 0.0) {
        return p;
    }
    return (1.0 - abs(p.yx)) * float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    float3 normal = normalize(input.world_normal);
    if (dot(normal, input.to_camera) < 0.0) {
        normal = -normal;
    }
#if defined(DREAM_ALPHA_MASK)
#if defined(DREAM_MATERIAL)
    // The game's `surface` has the last word on the alpha, as in the lit pass, where it runs with
    // the light as well. Here the base color is the texture's alone, without the material's tint.
    game::MaterialPixel pixel;
    pixel.uv = input.uv;
    pixel.position = input.world_position;
    pixel.normal = normal;
    pixel.tangent = float3(0.0, 0.0, 0.0);
    pixel.bitangent = float3(0.0, 0.0, 0.0);
    const float4 tangent = input.world_tangent;
    if (dot(tangent.xyz, tangent.xyz) >= 1e-12) {
        const float3 front = normalize(input.world_normal);
        const float side = dot(front, normal) < 0.0 ? -1.0 : 1.0;
        const float3 along = normalize(tangent.xyz - front * dot(front, tangent.xyz));
        pixel.tangent = along * side;
        pixel.bitangent = cross(front, along) * (tangent.w < 0.0 ? -side : side);
    }
    pixel.to_camera = normalize(input.to_camera);
    pixel.color = input.vertex_color;
    pixel.entity_values = input.entity_values.xy;
    pixel.more_entity_values = input.entity_values.zw;
    pixel.model_position = input.model_position;
    game::Surface surface;
    surface.base_color =
        DREAM_SAMPLE(base_color_texture, input.uv) * float4(1.0, 1.0, 1.0, input.alpha_and_cutoff.x);
    surface.metallic = 0.0;
    surface.roughness = 1.0;
    surface.occlusion = 1.0;
    surface.emissive = float3(0.0, 0.0, 0.0);
    surface.normal = normal;
    surface.unlit = false;
    game::Material.surface(pixel, surface);
    const float alpha = surface.base_color.a;
#else
    const float alpha = DREAM_SAMPLE(base_color_texture, input.uv).a * input.alpha_and_cutoff.x;
#endif
    if (alpha < input.alpha_and_cutoff.y) {
        discard;
    }
#endif
    // Clip space has +Y up, and a texture's first row is its top.
    const float2 now = input.now.xy / input.now.z;
    const float2 before = input.before.xy / max(input.before.z, 1e-4);
    // Kept to what the target's half floats hold, and away from the mark of an empty pixel.
    const float2 motion = clamp((before - now) * float2(0.5, -0.5), -8.0, 8.0);
    return float4(motion, folded(normal) + float2(input.no_decals, 0.0));
}
