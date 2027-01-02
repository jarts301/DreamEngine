// The first pass of enlarging while adding up frames (ADR 0203), at the scene's own size. For each
// pixel: how the nearest surface around it moved, how far away that is, and whether something hid
// it in the last frame, in which case nothing of it was added up yet.

#include "temporal_screen.slang"

struct LookConstants {
    // From this frame's clip space to the last one's, neither with its jitter, as columns.
    float4 clip_to_last[4];
    // xy: the scene's size in pixels. z: the near plane's distance. w: the far plane's.
    float4 scene;
    // x: 1 when there is a last frame.
    float4 last;
};

[[vk::push_constant]]
ConstantBuffer<LookConstants> constants : register(b1);

// The scene's depth, read texel by texel. Texture slot 1.
[[vk::binding(2, 0)]]
Texture2D<float> depth : register(t1);
// Its motion, in x and y. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> motion : register(t0);
// What this pass made of the last frame. Texture slot 3.
[[vk::binding(4, 0)]]
Texture2D<float4> last_look : register(t3);

int2 inside(int2 texel) {
    return clamp(texel, int2(0, 0), int2(constants.scene.xy) - 1);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = inside(int2(input.uv * constants.scene.xy));
    // The edge of something that moves then moves with it, not with what is behind.
    float nearest = 2.0;
    int2 nearest_texel = texel;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 at = inside(texel + int2(x, y));
            const float there = depth.Load(int3(at, 0));
            if (there < nearest) {
                nearest = there;
                nearest_texel = at;
            }
        }
    }
    const float near = constants.scene.z;
    const float far = constants.scene.w;
    const float distance = near * far / (far - nearest * (far - near));

    // Where the camera alone would have had it, and how far away.
    const float2 clip = float2(input.uv.x * 2.0 - 1.0, 1.0 - input.uv.y * 2.0);
    const float4 last = constants.clip_to_last[0] * clip.x + constants.clip_to_last[1] * clip.y +
                        constants.clip_to_last[2] * nearest + constants.clip_to_last[3];
    float2 moved = motion.Load(int3(nearest_texel, 0)).xy;
    if (moved.x > 100.0) {
        // Nothing drawn there: the surroundings, which only the camera's turning moves.
        const float2 there = last.xy / (abs(last.w) > 1e-6 ? last.w : 1e-6);
        moved = (there - clip) * float2(0.5, -0.5);
    }
    if (constants.last.x < 0.5) {
        return float4(moved, distance, 1.0);
    }
    // Hidden, when all that was seen around there was clearly nearer.
    const float last_distance = distance * abs(last.w);
    const int2 before = int2((input.uv + moved) * constants.scene.xy);
    float farthest = 0.0;
    for (int row = -1; row <= 1; ++row) {
        for (int column = -1; column <= 1; ++column) {
            farthest = max(farthest, last_look.Load(int3(inside(before + int2(column, row)), 0)).z);
        }
    }
    return float4(moved, distance, last_distance > farthest * 1.08 + 0.02 ? 1.0 : 0.0);
}
