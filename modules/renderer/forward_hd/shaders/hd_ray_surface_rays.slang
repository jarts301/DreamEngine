// What each pixel's surface is like, for reflections by rays (ADR 0202): its normal with its normal
// map, folded as hd_prepass.slang's, and its roughness, in z. In w is 1, or 0 where the ray scene
// doesn't have it, such as a plant. A short ray into the surface finds its material in the scene, so
// nothing is drawn again. Decals, such as puddles, are laid over it.

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"
#include "scene_uniforms.slang"
#include "ray_hits.slang"
#include "../../forward/shaders/decal_axes.slang"

// hd_prepass.slang's: the normal is in z and w.
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);
// As forward.slang reads them.
[[vk::binding(15, 0)]]
Texture2D<float4> decal_color : register(t13);
[[vk::binding(16, 0)]]
Texture2D<float4> decal_surface : register(t14);

float2 folded(float3 n) {
    const float2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z >= 0.0) {
        return p;
    }
    return (1.0 - abs(p.yx)) * float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return float4(0.0, 0.0, 1.0, 0.0);
    }
    const float distance = distance_of(depth);
    const float3 world = world_at(uv_of(texel), depth);
    const float3 geometric = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    const float reach = 0.01 + distance * 0.002;
    // As wide as a pixel, counted from the camera, over the little way it goes.
    const float pixel = 1.0 / (screen.up.w * screen.size.y);
    const RayHit hit = first_hit(world + geometric * reach, -geometric, reach * 2.0,
                                 pixel * distance / reach, true);
    if (!hit.any || dot(hit.facing, geometric) < 0.5) {
        return float4(folded(geometric), 1.0, 0.0);
    }
    float3 normal = hit.normal;
    float roughness = hit.roughness;
    if (screen.bounces.x > 0.5) {
        const float covered = saturate(decal_color.Load(int3(texel, 0)).a);
        if (covered > 0.0) {
            const float4 over = decal_surface.Load(int3(texel, 0));
            roughness = clamp(roughness * (1.0 - covered) + over.z, 0.045, 1.0);
            float3 across;
            float3 along;
            decal_axes(geometric, across, along);
            normal = normalize(normal + across * over.x + along * over.y);
        }
    }
    return float4(folded(normal), roughness, 1.0);
}
