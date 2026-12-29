// Ambient occlusion from half the scene's size to its full one, for the 'forward_hd' renderer (ADR
// 0163): the values around each pixel, blended without their noise, leaving out those of other
// surfaces, which are nearer or farther.

#include "screen.slang"

// Texture slot 0, read texel by texel.
[[vk::binding(1, 0)]]
Texture2D<float4> half_occlusion : register(t0);

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    const float distance = distance_of(depth);
    // In world space, how far from this surface's plane a neighbor may be. The plane's slope comes
    // from the two pixels beside this one, on whichever side is flatter.
    const float left = distance_of(depth_at(max(texel - int2(1, 0), int2(0, 0))));
    const float right = distance_of(depth_at(min(texel + int2(1, 0), int2(screen.size.xy) - 1)));
    const float above = distance_of(depth_at(max(texel - int2(0, 1), int2(0, 0))));
    const float below = distance_of(depth_at(min(texel + int2(0, 1), int2(screen.size.xy) - 1)));
    const float2 slope = float2(
        abs(distance - left) < abs(right - distance) ? distance - left : right - distance,
        abs(distance - above) < abs(below - distance) ? distance - above : below - distance);

    const int2 low = int2(input.uv * screen.size.zw * 0.5);
    const int2 last = int2(screen.size.zw * 0.5 + 0.5) - 1;
    float sum = 0.0;
    float weights = 0.0;
    for (int y = -2; y <= 1; ++y) {
        for (int x = -2; x <= 1; ++x) {
            const int2 at = clamp(low + int2(x, y) + int2(texel.x & 1, texel.y & 1), int2(0, 0), last);
            // The scene's texel that value was worked out for.
            const int2 from = texel_at((float2(at) + 0.5) / float2(last + 1));
            const float expected = distance + dot(slope, float2(from - texel));
            const float off = abs(distance_of(depth_at(from)) - expected) / (distance * 0.02 + 0.01);
            const float weight = max(1.0 - off, 0.0) + 1e-4;
            sum += half_occlusion.Load(int3(at, 0)).r * weight;
            weights += weight;
        }
    }
    const float light = sum / weights;
    return float4(light, light, light, 1.0);
}
