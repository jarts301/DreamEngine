// Takes the noise out of hd_shadow_rays.slang's shadows, for the 'forward_hd' renderer (ADR 0201):
// blends each pixel with those around it that are of the same surface. Then adds the shadows of what
// rays don't hit, such as characters, from their shadow map, and puts ambient occlusion beside them,
// in x, so that the lit shaders read all at once. Only for what traces rays, as the name's ending says.

#define DREAM_HD 1
#define DREAM_SCREEN_PER_DRAW 1
#define DREAM_NO_LIGHT_DATA 1

#include "screen.slang"
#include "scene_uniforms.slang"

// Texture slots 0, 3 and 8, read texel by texel.
[[vk::binding(1, 0)]]
Texture2D<float4> noisy : register(t0);
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);
[[vk::binding(14, 0)]]
Texture2D<float4> occlusion : register(t12);
// The map of what rays don't hit.
[[vk::binding(3, 0)]]
Sampler2DShadow shadow_map : register(t2) : register(s2);

#include "../../forward/shaders/shadows.slang"

// How much of each light what rays don't hit lets through.
float3 past_others(float3 world, float3 normal, float2 pixel) {
    float3 light = float3(1.0, 1.0, 1.0);
    if ((uint(screen.rays.w + 0.5) & 1) != 0) {
        light.x = sunlight(world, normal, pixel);
    }
    for (int lamp = 0; lamp < 2; ++lamp) {
        const float4 position_range = screen.ray_lamps[lamp * 3];
        const float4 direction_outer = screen.ray_lamps[lamp * 3 + 1];
        const float distance = length(position_range.xyz - world);
        if (distance >= position_range.w) {
            continue;
        }
        const float reached =
            light_shadow(screen.ray_lamps[lamp * 3 + 2], direction_outer.w < -1.5,
                         direction_outer.xyz, position_range, world, normal, distance,
                         screen.ray_lamp_offsets[lamp]);
        if (lamp == 0) {
            light.y = reached;
        } else {
            light.z = reached;
        }
    }
    return light;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    // White without ambient occlusion, as the slot then is.
    const float around = occlusion.Load(int3(texel, 0)).r;
    if (depth >= 1.0) {
        return float4(around, 1.0, 1.0, 1.0);
    }
    const float distance = distance_of(depth);
    const float3 position = world_at(uv_of(texel), depth);
    const float3 normal = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    const int2 last = int2(screen.size.xy) - 1;
    float3 sum = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            const int2 at = texel + int2(x, y);
            if (any(at < 0) || any(at > last)) {
                continue;
            }
            // How far off this surface's plane it is, and how much it faces elsewhere.
            const float3 away = world_at(uv_of(at), depth_at(at)) - position;
            const float off = abs(dot(away, normal)) / (distance * 0.004 + 0.002);
            const float turned = saturate(dot(normal, unfolded(scene_motion.Load(int3(at, 0)).zw)));
            const float weight = saturate(1.0 - off) * turned * turned * turned * turned *
                                 exp(-float(x * x + y * y) * 0.2);
            sum += noisy.Load(int3(at, 0)).yzw * weight;
            weights += weight;
        }
    }
    float3 light = weights > 0.0 ? sum / weights : noisy.Load(int3(texel, 0)).yzw;
    if ((uint(screen.rays.w + 0.5) & 2) != 0) {
        light = min(light, past_others(position, normal, input.position.xy));
    }
    return float4(around, light);
}
