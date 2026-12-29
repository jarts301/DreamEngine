// Temporal anti-aliasing for the 'forward_hd' renderer (ADR 0163). Each frame is drawn a fraction
// of a pixel off from the last, and added to what the frames before it added up to, looked up where
// each surface was then. What was there but no longer fits this frame's colors around the pixel is
// pulled back to them, so what comes into view or changes leaves no trail.

#include "screen.slang"

// The frame just drawn, read texel by texel. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> scene : register(t0);
// hd_prepass.slang's: the motion is in x and y. Texture slot 3.
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);
// What the frames before added up to, filtered and clamped to its edges. Texture slot 8.
[[vk::binding(14, 0)]]
Sampler2D history : register(t12) : register(s8);

// Colors are averaged as a tone curve would show them, so one very bright sample doesn't outweigh
// the rest, and flicker.
float3 dimmed(float3 color) {
    return color / (1.0 + max(color.r, max(color.g, color.b)));
}

float3 undimmed(float3 color) {
    return color / max(1.0 - max(color.r, max(color.g, color.b)), 1.0 / 60000.0);
}

// Brightness and two of color, in which the colors around a pixel fill a tighter box.
float3 to_ycocg(float3 c) {
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b,
                  -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 from_ycocg(float3 c) {
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

float3 scene_at(int2 texel) {
    const int2 inside = clamp(texel, int2(0, 0), int2(screen.size.xy) - 1);
    return to_ycocg(dimmed(clamp(scene.Load(int3(inside, 0)).rgb, 0.0, 60000.0)));
}

// The history between texels, by a Catmull-Rom curve, which keeps it sharp where plain filtering
// would blur it a little more each frame: 5 filtered reads in place of 16.
float3 history_at(float2 uv) {
    const float2 size = screen.size.xy;
    const float2 at = uv * size;
    const float2 middle = floor(at - 0.5) + 0.5;
    const float2 f = at - middle;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 uv0 = (middle - 1.0) / size;
    const float2 uv12 = (middle + w2 / w12) / size;
    const float2 uv3 = (middle + 2.0) / size;
    float4 sum = float4(history.SampleLevel(float2(uv12.x, uv0.y), 0.0).rgb, 1.0) * (w12.x * w0.y);
    sum += float4(history.SampleLevel(float2(uv0.x, uv12.y), 0.0).rgb, 1.0) * (w0.x * w12.y);
    sum += float4(history.SampleLevel(uv12, 0.0).rgb, 1.0) * (w12.x * w12.y);
    sum += float4(history.SampleLevel(float2(uv3.x, uv12.y), 0.0).rgb, 1.0) * (w3.x * w12.y);
    sum += float4(history.SampleLevel(float2(uv12.x, uv3.y), 0.0).rgb, 1.0) * (w12.x * w3.y);
    return max(sum.rgb / sum.w, 0.0);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float3 now = scene_at(texel);

    // The colors around, and the nearest surface among them, whose motion is taken: the edge of
    // something that moves then moves with it, not with what is behind.
    float3 mean = float3(0.0, 0.0, 0.0);
    float3 squares = float3(0.0, 0.0, 0.0);
    float3 low = now;
    float3 high = now;
    float nearest = 2.0;
    int2 nearest_texel = texel;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 at = clamp(texel + int2(x, y), int2(0, 0), int2(screen.size.xy) - 1);
            const float3 color = scene_at(at);
            mean += color;
            squares += color * color;
            low = min(low, color);
            high = max(high, color);
            const float depth = depth_at(at);
            if (depth < nearest) {
                nearest = depth;
                nearest_texel = at;
            }
        }
    }
    float2 motion = scene_motion.Load(int3(nearest_texel, 0)).xy;
    if (motion.x > 100.0) {
        // Nothing drawn there: the surroundings, which only the camera's turning moves.
        const float2 clip = float2(input.uv.x * 2.0 - 1.0, 1.0 - input.uv.y * 2.0);
        const float4 last = screen.clip_to_last[0] * clip.x + screen.clip_to_last[1] * clip.y +
                            screen.clip_to_last[2] + screen.clip_to_last[3];
        const float2 there = last.xy / (abs(last.w) > 1e-6 ? last.w : 1e-6);
        motion = (there - clip) * float2(0.5, -0.5);
    }
    const float2 before = input.uv + motion;
    if (screen.temporal.x < 0.5 || any(before < 0.0) || any(before > 1.0)) {
        return float4(undimmed(from_ycocg(now)), 1.0);
    }

    mean /= 9.0;
    const float3 spread = sqrt(max(squares / 9.0 - mean * mean, 0.0)) * 1.25;
    const float3 box_low = max(low, mean - spread);
    const float3 box_high = min(high, mean + spread);
    float3 kept = to_ycocg(dimmed(history_at(before)));
    // Pulled along the line to the box's middle until it is inside.
    const float3 center = (box_low + box_high) * 0.5;
    const float3 half_size = max((box_high - box_low) * 0.5, 1e-4);
    const float3 offset = kept - center;
    const float3 outside = abs(offset / half_size);
    const float farthest = max(outside.x, max(outside.y, outside.z));
    if (farthest > 1.0) {
        kept = center + offset / farthest;
    }
    // A still picture averages about 16 frames, and a fast one fewer, as each lookup blurs a little.
    const float pixels = length(motion * screen.size.xy);
    const float share = lerp(0.06, 0.15, saturate(pixels / 16.0));
    return float4(undimmed(max(from_ycocg(lerp(kept, now, share)), 0.0)), 1.0);
}
