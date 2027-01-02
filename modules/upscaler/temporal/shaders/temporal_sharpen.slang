// The last pass of enlarging while adding up frames (ADR 0203): brings out what averaging softened.
// A pixel moves away from its neighbors' average, but hardly past the brightest or darkest of them,
// so edges get no rims. What the next frame is added to stays as it was.

#include "temporal_screen.slang"

struct SharpenConstants {
    // xy: the window's size. z: how much to sharpen, from 0 to 1.
    float4 picture;
};

[[vk::push_constant]]
ConstantBuffer<SharpenConstants> constants : register(b1);

// What the frames added up to, read texel by texel. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> picture : register(t0);

float3 texel(int2 at) {
    return dimmed(
        picture.Load(int3(clamp(at, int2(0, 0), int2(constants.picture.xy) - 1), 0)).rgb);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 at = int2(input.uv * constants.picture.xy);
    const float3 middle = texel(at);
    const float3 above = texel(at + int2(0, -1));
    const float3 left = texel(at + int2(-1, 0));
    const float3 right = texel(at + int2(1, 0));
    const float3 below = texel(at + int2(0, 1));
    const float3 low = min(middle, min(min(above, below), min(left, right)));
    const float3 high = max(middle, max(max(above, below), max(left, right)));
    const float3 past = (high - low) * 0.1;
    const float3 average = (above + left + right + below) * 0.25;
    const float3 sharp = middle + (middle - average) * constants.picture.z;
    return float4(undimmed(clamp(sharp, max(low - past, 0.0), min(high + past, 0.9999))), 1.0);
}
