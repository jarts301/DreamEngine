// Adds hd_light_rays.slang's light to that of the frames before, where the same surface was in them
// (ADR 0202).

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"
#include "scene_uniforms.slang"
#include "ray_hits.slang"
#include "ray_light.slang"
#include "ray_history.slang"

[[vk::binding(1, 0)]]
Texture2D<float4> noisy : register(t0);
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 pixel = int2(input.position.xy);
    const int2 texel = min(pixel * 2, int2(screen.size.xy) - 1);
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 uv = uv_of(texel);
    const float3 world = world_at(uv, depth);
    const float2 before = uv + scene_motion.Load(int3(texel, 0)).xy;
    const float4 kept = history_at(before, was_at(world).z, 2);
    const float3 now = noisy.Load(int3(pixel, 0)).rgb;
    // The mean of as many frames as there were, up to so many, which are fewer while lights change.
    const float frames = min(kept.a + 1.0, screen.bounces.x);
    return float4(lerp(kept.rgb, now, 1.0 / frames), frames);
}
