// Keeps the finished picture of the scene, with how far away each pixel is in its opacity, for the
// next frame's reflections to look through (ADR 0188).

#include "screen.slang"

// The scene. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> scene : register(t0);

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    // The sky is behind everything.
    const float distance = depth >= 1.0 ? 60000.0 : distance_of(depth);
    return float4(clamp(scene.Load(int3(texel, 0)).rgb, 0.0, 60000.0), distance);
}
