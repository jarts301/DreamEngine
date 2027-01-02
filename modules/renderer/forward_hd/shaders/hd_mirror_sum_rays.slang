// Adds hd_mirror_rays.slang's reflections to those of the frames before (ADR 0202). What a smooth
// surface mirrors moves on the screen as if it were behind it, and what a rough one does, with the
// surface. What no longer fits this frame is pulled back to it.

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
[[vk::binding(16, 0)]]
Texture2D<float4> ray_surface : register(t14);

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float4 now = noisy.Load(int3(texel, 0));
    if (now.a <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float roughness = ray_surface.Load(int3(texel, 0)).z;
    const int2 last = int2(screen.size.xy) - 1;
    float3 mean = float3(0.0, 0.0, 0.0);
    float3 squares = float3(0.0, 0.0, 0.0);
    float nearest = now.a;
    float count = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            const float4 near = noisy.Load(int3(clamp(texel + int2(x, y), int2(0, 0), last), 0));
            if (near.a > 0.0) {
                mean += near.rgb;
                squares += near.rgb * near.rgb;
                nearest = min(nearest, near.a);
                count += 1.0;
            }
        }
    }
    mean /= count;
    const float3 spread = sqrt(max(squares / count - mean * mean, 0.0));

    const float2 uv = uv_of(texel);
    const float3 world = world_at(uv, depth_at(texel));
    const float3 from_eye = world - screen.eye.xyz;
    const float distance = length(from_eye);
    const float3 stood = was_at(world);
    const float2 moved = uv + scene_motion.Load(int3(texel, 0)).xy;
    const float3 behind = was_at(screen.eye.xyz + from_eye * ((distance + now.a) / distance));
    const float2 before =
        lerp(behind.xy + (moved - stood.xy), moved, saturate(roughness * 4.0 - 0.4));
    const float4 kept = history_at(before, stood.z, 1);

    const float loose = lerp(1.0, 2.0, saturate(roughness * 3.0));
    const float3 fitted =
        clamp(kept.rgb, mean - spread * loose - 0.002, mean + spread * loose + 0.002);
    const float frames = min(kept.a + 1.0, lerp(6.0, 24.0, saturate(roughness * 4.0)));
    return float4(lerp(fitted, now.rgb, 1.0 / frames), frames);
}
