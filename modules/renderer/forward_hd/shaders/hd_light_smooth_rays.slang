// Takes the rest of the noise out of the light between surfaces (ADR 0202): blends each pixel with
// those around it on the same surface, in a few runs, each twice as far apart.

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"

[[vk::binding(1, 0)]]
Texture2D<float4> noisy : register(t0);
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 pixel = int2(input.position.xy);
    const int2 last_texel = int2(screen.size.xy) - 1;
    const int2 texel = min(pixel * 2, last_texel);
    const float4 middle = noisy.Load(int3(pixel, 0));
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return middle;
    }
    const float distance = distance_of(depth);
    const float3 position = world_at(uv_of(texel), depth);
    const float3 normal = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    const int apart = int(screen.bounces.x + 0.5);
    const int2 last = int2(screen.size.zw) - 1;
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    float weights = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            const int2 at = pixel + int2(x, y) * apart;
            if (any(at < 0) || any(at > last)) {
                continue;
            }
            const int2 there = min(at * 2, last_texel);
            const float there_depth = depth_at(there);
            if (there_depth >= 1.0) {
                continue;
            }
            const float3 away = world_at(uv_of(there), there_depth) - position;
            const float off = abs(dot(away, normal)) / (distance * 0.006 + 0.004);
            const float turned =
                saturate(dot(normal, unfolded(scene_motion.Load(int3(there, 0)).zw)));
            const float squared = turned * turned;
            const float weight = saturate(1.0 - off) * squared * squared * squared * squared *
                                 exp(-float(x * x + y * y) * 0.35);
            sum += noisy.Load(int3(at, 0)) * weight;
            weights += weight;
        }
    }
    return weights > 1e-4 ? sum / weights : middle;
}
