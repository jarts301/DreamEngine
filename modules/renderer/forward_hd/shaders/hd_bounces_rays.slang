// What the lit shaders read of reflections and of light between surfaces (ADR 0202), one above the
// other in one image: above, what each pixel mirrors, and how much that replaces, in w; below, the
// light it gets from all around, and whether there is any, in w. Takes the last noise out of the
// first, and makes the second as large as the scene.

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"

// hd_mirror_sum_rays.slang's, and hd_light_smooth_rays.slang's. Texture slots 0 and 8.
[[vk::binding(1, 0)]]
Texture2D<float4> mirrored : register(t0);
[[vk::binding(14, 0)]]
Texture2D<float4> light : register(t12);
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);
[[vk::binding(16, 0)]]
Texture2D<float4> ray_surface : register(t14);

float4 reflections_at(int2 texel) {
    const float4 middle = mirrored.Load(int3(texel, 0));
    if (screen.bounces.x < 0.5 || middle.a <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float4 surface = ray_surface.Load(int3(texel, 0));
    const float roughness = surface.z;
    const float most = screen.bounces.z;
    const float sure = saturate((most - roughness) / (most * 0.3));
    if (roughness < 0.06) {
        return float4(middle.rgb, sure);
    }
    const float depth = depth_at(texel);
    const float distance = distance_of(depth);
    const float3 position = world_at(uv_of(texel), depth);
    const float3 normal = unfolded(surface.xy);
    const int2 last = int2(screen.size.xy) - 1;
    // Farther apart where few frames are added up yet.
    const int apart = roughness > 0.25 && middle.a < 8.0 ? 2 : 1;
    const float narrow = lerp(1.5, 0.15, saturate(roughness * 3.0));
    float3 sum = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    for (int y = -3; y <= 3; ++y) {
        for (int x = -3; x <= 3; ++x) {
            const int2 at = texel + int2(x, y) * apart;
            if (any(at < 0) || any(at > last)) {
                continue;
            }
            const float4 near = mirrored.Load(int3(at, 0));
            const float4 other = ray_surface.Load(int3(at, 0));
            if (near.a <= 0.0) {
                continue;
            }
            const float3 away = world_at(uv_of(at), depth_at(at)) - position;
            const float off = abs(dot(away, normal)) / (distance * 0.006 + 0.004);
            const float turned = saturate(dot(normal, unfolded(other.xy)));
            const float weight = saturate(1.0 - off) * pow(turned, 32.0) *
                                 saturate(1.0 - abs(other.z - roughness) * 5.0) *
                                 exp(-float(x * x + y * y) * narrow);
            // As a tone curve would show them, so that one bright speck doesn't outweigh the rest.
            sum += near.rgb / (1.0 + max(near.r, max(near.g, near.b))) * weight;
            weights += weight;
        }
    }
    if (weights <= 1e-4) {
        return float4(middle.rgb, sure);
    }
    const float3 mean = sum / weights;
    return float4(mean / max(1.0 - max(mean.r, max(mean.g, mean.b)), 1e-4), sure);
}

float4 light_at(int2 texel) {
    const float depth = depth_at(texel);
    if (screen.bounces.y < 0.5 || depth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float distance = distance_of(depth);
    const float3 position = world_at(uv_of(texel), depth);
    const float3 normal = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    uint width;
    uint height;
    light.GetDimensions(width, height);
    const int2 last = int2(width, height) - 1;
    const int2 low = texel / 2;
    const float2 share = float2(texel - low * 2) * 0.5;
    float3 sum = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    // The four around it, and where none of them is of the same surface, farther ones.
    for (int reach = 1; reach <= 3 && weights < 1e-3; ++reach) {
        for (int y = 1 - reach; y <= reach; ++y) {
            for (int x = 1 - reach; x <= reach; ++x) {
                const int2 at = clamp(low + int2(x, y), int2(0, 0), last);
                const int2 there = min(at * 2, int2(screen.size.xy) - 1);
                const float there_depth = depth_at(there);
                if (there_depth >= 1.0) {
                    continue;
                }
                const float2 near = saturate(1.0 - abs(float2(x, y) - share) / float(reach));
                const float3 away = world_at(uv_of(there), there_depth) - position;
                const float off = abs(dot(away, normal)) / (distance * 0.006 + 0.004);
                const float turned =
                    saturate(dot(normal, unfolded(scene_motion.Load(int3(there, 0)).zw)));
                const float weight = (near.x * near.y + 0.01) * saturate(1.0 - off) * turned *
                                     turned * turned * turned;
                sum += light.Load(int3(at, 0)).rgb * weight;
                weights += weight;
            }
        }
    }
    if (weights < 1e-3) {
        return float4(light.Load(int3(min(low, last), 0)).rgb, 1.0);
    }
    return float4(sum / weights, 1.0);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 pixel = int2(input.position.xy);
    const int height = int(screen.size.y);
    return pixel.y < height ? reflections_at(pixel) : light_at(pixel - int2(0, height));
}
