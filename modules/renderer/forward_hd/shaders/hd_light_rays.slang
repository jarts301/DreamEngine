// The light that reaches each pixel from the surfaces and the sky around it, by rays (ADR 0202), at
// half the scene's size: a few go out from it every which way, and bring back the light of what they
// meet. hd_light_sum_rays.slang adds it up over the frames. Only for Vulkan.

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"
#include "scene_uniforms.slang"
#include "ray_hits.slang"
#include "ray_light.slang"

[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion;

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const uint2 pixel = uint2(input.position.xy);
    const int2 texel = min(int2(pixel) * 2, int2(screen.size.xy) - 1);
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float3 normal = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    const float3 from =
        off_surface(world_at(uv_of(texel), depth), normal, distance_of(depth));
    const int count = max(int(screen.bounces.y + 0.5), 1);
    float3 sum = float3(0.0, 0.0, 0.0);
    for (int index = 0; index < count; ++index) {
        const uint which = uint(index) * 3u;
        const float3 way = scattered(normal, even_noise(pixel, uint(screen.bounces.w) * uint(count) + uint(index)));
        const RayHit hit = first_hit(from, way, 1000.0, 0.15, false);
        float3 light = hit.any ? light_from(hit, way, 1, ray_noise(pixel, which + 1u),
                                            ray_noise(pixel, which + 2u))
                               : surroundings(way, 0.5);
        // A very bright speck, seen by one ray in hundreds, would show as a spot.
        light *= min(1.0, 12.0 / max(brightness(light), 1e-4));
        sum += light;
    }
    return float4(sum / float(count), 1.0);
}
