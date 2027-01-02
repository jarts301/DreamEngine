// The second pass of enlarging while adding up frames (ADR 0203), at the window's size. Each frame
// draws the scene a fraction of a pixel off from the last, so its pixels land on other places
// between the window's. Each is added to the window's pixels that it lands on, by how near their
// middles it does, to what the frames before added up to there.

#include "temporal_screen.slang"

struct AddConstants {
    // xy: the scene's size in pixels. zw: the window's.
    float4 sizes;
    // xy: how far the scene was moved, in pixels of its own, to the right and down. z: how many
    // whole samples a pixel remembers at most. w: 1 when there is something to add to.
    float4 frame;
};

[[vk::push_constant]]
ConstantBuffer<AddConstants> constants : register(b1);

// The frame just drawn, read texel by texel. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> scene : register(t0);
// What temporal_look.slang made of it. Texture slot 3.
[[vk::binding(4, 0)]]
Texture2D<float4> look : register(t3);
// What the frames before added up to, and in its opacity how many samples that took. Texture slot 8.
[[vk::binding(14, 0)]]
Sampler2D history : register(t12) : register(s8);

// How fast a sample counts for less, the farther from a pixel's middle it lands.
static const float k_narrow = 2.29;

// The history between texels, by a Catmull-Rom curve, which keeps it sharp where plain filtering
// would blur it a little more each frame: 5 filtered reads in place of 16.
float3 history_at(float2 uv) {
    const float2 size = constants.sizes.zw;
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
    const int2 last_texel = int2(constants.sizes.xy) - 1;
    const float2 ratio = constants.sizes.zw / constants.sizes.xy;
    // Where the middle of the window's pixel is in the scene as it was drawn.
    const float2 place = input.uv * constants.sizes.xy + constants.frame.xy;
    const int2 texel = int2(floor(place));

    // The samples around: as a narrow average, for what lands on this pixel of the window, and as
    // a wide one, for a pixel that has nothing yet.
    float3 narrow = float3(0.0, 0.0, 0.0);
    float3 wide = float3(0.0, 0.0, 0.0);
    float narrow_weight = 0.0;
    float wide_weight = 0.0;
    float3 mean = float3(0.0, 0.0, 0.0);
    float3 squares = float3(0.0, 0.0, 0.0);
    float3 low = float3(10.0, 10.0, 10.0);
    float3 high = float3(-10.0, -10.0, -10.0);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 at = texel + int2(x, y);
            const int2 read = clamp(at, int2(0, 0), last_texel);
            const float3 color =
                to_ycocg(dimmed(clamp(scene.Load(int3(read, 0)).rgb, 0.0, 60000.0)));
            const float2 away = float2(at) + 0.5 - place;
            const float2 pixels_away = away * ratio;
            const float near = exp(-k_narrow * dot(pixels_away, pixels_away));
            const float around = exp(-k_narrow * dot(away, away));
            narrow += color * near;
            narrow_weight += near;
            wide += color * around;
            wide_weight += around;
            mean += color;
            squares += color * color;
            low = min(low, color);
            high = max(high, color);
        }
    }
    narrow /= max(narrow_weight, 1e-20);
    wide /= wide_weight;
    const float counts = clamp(narrow_weight, 0.02, 1.0);

    const float4 seen = look.Load(int3(clamp(texel, int2(0, 0), last_texel), 0));
    const float2 before = input.uv + seen.xy;
    if (constants.frame.w < 0.5 || seen.w > 0.5 || any(before < 0.0) || any(before > 1.0)) {
        return float4(undimmed(max(from_ycocg(wide), 0.0)), counts);
    }

    const float most = constants.frame.z;
    float samples = min(history.SampleLevel(before, 0.0).a, most);
    float3 kept = to_ycocg(dimmed(history_at(before)));
    // What no longer fits this frame's colors around the pixel is pulled back to them. Where
    // nothing moves and much was added up, it has more room: a thin thing that this frame's pixels
    // miss stays.
    const float pixels = length(seen.xy * constants.sizes.zw);
    // Each lookup blurs a little, so what moves remembers less.
    samples = min(samples, lerp(most, 5.0, saturate(pixels / 4.0)));
    const float still = saturate(1.0 - pixels * 2.0) * saturate(samples / most);
    mean /= 9.0;
    const float3 spread = sqrt(max(squares / 9.0 - mean * mean, 0.0));
    const float3 box_low = lerp(max(low, mean - spread * 0.9), mean - spread * 3.0, still);
    const float3 box_high = lerp(min(high, mean + spread * 0.9), mean + spread * 3.0, still);
    const float3 center = (box_low + box_high) * 0.5;
    const float3 half_size = max((box_high - box_low) * 0.5, 1e-4);
    const float3 offset = kept - center;
    const float3 outside = abs(offset / half_size);
    const float farthest = max(outside.x, max(outside.y, outside.z));
    if (farthest > 1.0) {
        kept = center + offset / farthest;
        // What was pulled far tells less than what it was made of.
        samples *= lerp(1.0, 0.3, saturate((farthest - 1.0) * 2.0));
    }
    // A pixel that remembers little takes the wide average, which has something for each, and adds
    // as much of it as its neighbors do, so rows that a sample landed on don't show between others.
    const float settled = saturate(samples / 9.0);
    const float3 now = lerp(wide, narrow, settled);
    const float adds = lerp(0.5, counts, settled);
    const float total = samples + adds;
    return float4(undimmed(max(from_ycocg(lerp(kept, now, adds / total)), 0.0)),
                  min(total, most));
}
