// The first pass of making the picture between two frames (ADR 0204), at the scene's own size. For
// each pixel: how its surface moved, how far away it is, and how far away it was in the last frame.

#include "midway_screen.slang"

struct LookConstants {
    // From this frame's clip space to the last one's, as columns.
    float4 clip_to_last[4];
    // xy: the scene's size in pixels. z: the near plane's distance. w: the far plane's.
    float4 scene;
};

[[vk::push_constant]]
ConstantBuffer<LookConstants> constants : register(b1);

// The scene's depth, read texel by texel. Texture slot 1.
[[vk::binding(2, 0)]]
Texture2D<float> depth : register(t1);
// Its motion, in x and y. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> motion : register(t0);

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = clamp(int2(input.uv * constants.scene.xy), int2(0, 0),
                             int2(constants.scene.xy) - 1);
    const float there = depth.Load(int3(texel, 0));
    const float near = constants.scene.z;
    const float far = constants.scene.w;
    const float distance = near * far / (far - there * (far - near));

    // Where the camera alone would have had it, and how far away.
    const float2 clip = float2(input.uv.x * 2.0 - 1.0, 1.0 - input.uv.y * 2.0);
    const float4 last = constants.clip_to_last[0] * clip.x + constants.clip_to_last[1] * clip.y +
                        constants.clip_to_last[2] * there + constants.clip_to_last[3];
    float2 moved = motion.Load(int3(texel, 0)).xy;
    if (moved.x > 100.0) {
        // Nothing drawn there: the surroundings, which only the camera's turning moves.
        const float2 before = last.xy / (abs(last.w) > 1e-6 ? last.w : 1e-6);
        moved = (before - clip) * float2(0.5, -0.5);
    }
    return float4(moved, distance, distance * abs(last.w));
}
