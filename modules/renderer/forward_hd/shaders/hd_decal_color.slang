// Decals for the 'forward_hd' renderer (ADR 0165): pictures laid over the scene's surfaces, such as
// stains, cracks, posters and leaves, drawn after the first pass and before the lights, which then
// light them as part of the surface. Each is a box: what of the scene is inside it gets the picture,
// projected along the box's -Z, as a slide projector would.
//
// They are drawn twice, into two targets that forward.slang's add_decals reads: here their color,
// and with DREAM_DECAL_SURFACE, in hd_decal_surface.slang, how they tilt the surface's normal and
// how rough they are. Both are multiplied by how much the decal covers, so that a later one goes
// over an earlier one.

#define DREAM_OWN_VERTICES 1
#include "screen.slang"
#include "../../forward/shaders/decal_axes.slang"

struct DecalConstants {
    // From the world to clip space, as columns, with this frame's jitter.
    float4 world_to_clip[4];
};

[[vk::push_constant]]
ConstantBuffer<DecalConstants> constants : register(b1);

// sRGB colors with straight alpha. Texture slot 0.
[[vk::binding(1, 0)]]
Sampler2D decal_picture : register(t0) : register(s0);
// Tangent-space normals, flat without one. Texture slot 3.
[[vk::binding(4, 0)]]
Sampler2D decal_normals : register(t3) : register(s3);
// hd_prepass.slang's: the normal is in z and w. Texture slot 8.
[[vk::binding(14, 0)]]
Texture2D<float4> scene_motion : register(t12);

struct DecalInput {
    // A corner of the box, from -0.5 to 0.5.
    [[vk::location(0)]] float3 corner : POSITION;
    // Each decal's: the rows of the matrix from its box to the world, and of the one back; its
    // color, with its opacity; and its roughness, how strongly its normals tilt the surface, and
    // the cosines of the angles at which it has faded away and starts to.
    [[vk::location(1)]] float4 to_world_x : BOX0;
    [[vk::location(2)]] float4 to_world_y : BOX1;
    [[vk::location(3)]] float4 to_world_z : BOX2;
    [[vk::location(4)]] float4 to_box_x : WORLD0;
    [[vk::location(5)]] float4 to_box_y : WORLD1;
    [[vk::location(6)]] float4 to_box_z : WORLD2;
    [[vk::location(7)]] float4 color : COLOR;
    [[vk::location(8)]] float4 look : LOOK;
};

struct DecalOutput {
    float4 position : SV_Position;
    nointerpolation float4 to_world_x : BOX0;
    nointerpolation float4 to_world_y : BOX1;
    nointerpolation float4 to_world_z : BOX2;
    nointerpolation float4 to_box_x : WORLD0;
    nointerpolation float4 to_box_y : WORLD1;
    nointerpolation float4 to_box_z : WORLD2;
    nointerpolation float4 color : COLOR;
    nointerpolation float4 look : LOOK;
};

[shader("vertex")]
DecalOutput vertex_main(DecalInput input) {
    const float4 corner = float4(input.corner, 1.0);
    const float3 world = float3(dot(input.to_world_x, corner), dot(input.to_world_y, corner),
                                dot(input.to_world_z, corner));
    DecalOutput output;
    output.position = constants.world_to_clip[0] * world.x + constants.world_to_clip[1] * world.y +
                      constants.world_to_clip[2] * world.z + constants.world_to_clip[3];
    output.to_world_x = input.to_world_x;
    output.to_world_y = input.to_world_y;
    output.to_world_z = input.to_world_z;
    output.to_box_x = input.to_box_x;
    output.to_box_y = input.to_box_y;
    output.to_box_z = input.to_box_z;
    output.color = input.color;
    output.look = input.look;
    return output;
}

// Where in the picture the surface's plane is as seen through a texel, less where it is at `place`.
// Worked out from the plane, not from the texel beside this one, which may be of something else and
// would then read far too small a version of the picture, along edges.
float2 step_to(int2 texel, float3 place, float3 normal, DecalOutput input) {
    const float3 toward = world_at(uv_of(texel), 1.0) - screen.eye.xyz;
    const float facing = dot(toward, normal);
    if (abs(facing) < 1e-6) {
        return float2(1.0, 1.0);
    }
    const float3 there =
        screen.eye.xyz + toward * (dot(place - screen.eye.xyz, normal) / facing) - place;
    return clamp(float2(dot(input.to_box_x.xyz, there), -dot(input.to_box_y.xyz, there)), -1.0,
                 1.0);
}

[shader("fragment")]
float4 fragment_main(DecalOutput input) : SV_Target {
    const int2 texel = int2(input.position.xy);
    const float depth = depth_at(texel);
    const float2 folded = scene_motion.Load(int3(texel, 0)).zw;
    if (depth >= 1.0 || folded.x > 2.0) {
        discard;
    }
    const float3 place = world_at(uv_of(texel), depth);
    const float4 point = float4(place, 1.0);
    const float3 in_box = float3(dot(input.to_box_x, point), dot(input.to_box_y, point),
                                 dot(input.to_box_z, point));
    if (any(abs(in_box) > 0.5)) {
        discard;
    }
    const float3 normal = unfolded(folded);
    // On surfaces turned from the box's front, where the picture would smear, and by its front and
    // back, it fades away.
    const float3 out_of_box = normalize(
        float3(input.to_world_x.z, input.to_world_y.z, input.to_world_z.z));
    const float fade = smoothstep(input.look.z, input.look.w, dot(normal, out_of_box)) *
                       saturate((0.5 - abs(in_box.z)) * 10.0);
    const float2 uv = float2(in_box.x + 0.5, 0.5 - in_box.y);
    const float2 across = step_to(texel + int2(1, 0), place, normal, input);
    const float2 down = step_to(texel + int2(0, 1), place, normal, input);
    const float4 picture = decal_picture.SampleGrad(uv, across, down) * input.color;
    const float covered = saturate(picture.a) * fade;
    if (covered < 0.002) {
        discard;
    }
#if defined(DREAM_DECAL_SURFACE)
    const float3 mapped = decal_normals.SampleGrad(uv, across, down).xyz * 2.0 - 1.0;
    const float2 slope = mapped.xy * (input.look.y / max(mapped.z, 0.2));
    const float3 right = normalize(
        float3(input.to_world_x.x, input.to_world_y.x, input.to_world_z.x));
    const float3 up = normalize(
        float3(input.to_world_x.y, input.to_world_y.y, input.to_world_z.y));
    const float3 tilt = right * slope.x + up * slope.y;
    float3 first;
    float3 second;
    decal_axes(normal, first, second);
    return float4(dot(tilt, first) * covered, dot(tilt, second) * covered,
                  input.look.x * covered, covered);
#else
    return float4(picture.rgb * covered, covered);
#endif
}
