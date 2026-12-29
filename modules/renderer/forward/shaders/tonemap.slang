// Turns the renderer's HDR scene into the window's colors (ADR 0028): exposure, then Khronos PBR
// Neutral, which keeps colors as the materials have them up to about 0.8 and rolls brighter ones off
// toward white. Output is linear, and the window's sRGB format encodes it.
//
// The scene is texture slot 1: binding 2 / registers t1 and s1, and the settings are the push
// constants, register b1 (ADR 0013, 0027). With bloom (ADR 0040), its largest image, a quarter of
// the scene's size, is slot 3: binding 4 / registers t3 and s3, added here, which saves a pass over
// the whole scene.
//
// The 'forward_hd' renderer's hd_tonemap defines DREAM_HD, which adds the scene's color grading (ADR
// 0166).

struct ToneMapConstants {
    // x: exposure, a factor on the scene's colors. y: 1 for PBR Neutral, 0 to only clamp. z: how
    // much of the bloom to add, 0 without it. w: with DREAM_HD, 1 to encode the colors as sRGB has
    // them, for a target that doesn't, as an upscaler reads them (ADR 0167).
    float4 settings;
    // xy: one texel of the bloom image, in texture coordinates. z: with a color table, how many
    // steps of each color it has.
    float4 bloom_texel;
#if defined(DREAM_HD)
    // The scene's color grading (ADR 0166). rgb: a factor on the light, for its exposure and white
    // balance. w: 1 with grading, 0 without.
    float4 balance;
    // Then, of the picture as the window shows it: rgb: added to the dark, and w: contrast.
    float4 lift_contrast;
    // rgb: one over the powers of the middle, and w: saturation.
    float4 gamma_saturation;
    // rgb: factors on the bright. w: how much of the color table to use, 0 without one.
    float4 gain_table;
#endif
};

[[vk::push_constant]]
ConstantBuffer<ToneMapConstants> constants : register(b1);

[[vk::binding(2, 0)]]
Sampler2D scene : register(t1) : register(s1);

[[vk::binding(4, 0)]]
Sampler2D bloom : register(t3) : register(s3);

// Slot 3's sampler repeats, so taps are kept inside the image, where the edges stay clean.
float3 bloom_tap(float2 uv, float2 offset) {
    const float2 texel = constants.bloom_texel.xy;
    const float2 at = clamp(uv + offset * texel, texel * 0.5, 1.0 - texel * 0.5);
    return bloom.SampleLevel(at, 0.0).rgb;
}

#if defined(DREAM_HD)
// The color table: squares of red across and green down, one for each step of blue, side by side.
// Texture slot 8.
[[vk::binding(14, 0)]]
Sampler2D color_table : register(t12) : register(s8);
#endif

struct VertexInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    VertexOutput output;
    output.position = float4(input.position, 0.5, 1.0);
    output.uv = input.uv;
    return output;
}

// The Khronos PBR Neutral tone mapper, as its specification gives it.
float3 pbr_neutral(float3 color) {
    const float start_compression = 0.8 - 0.04;
    const float desaturation = 0.15;

    const float x = min(color.r, min(color.g, color.b));
    const float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;

    const float peak = max(color.r, max(color.g, color.b));
    if (peak < start_compression) {
        return color;
    }
    const float d = 1.0 - start_compression;
    const float new_peak = 1.0 - d * d / (peak + d - start_compression);
    color *= new_peak / peak;

    const float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    return lerp(color, float3(new_peak, new_peak, new_peak), g);
}

#if defined(DREAM_HD)
// sRGB's curve, by which numbers from 0 to 1 are as far apart as they look.
float3 encoded(float3 light) {
    return select(light <= 0.0031308, light * 12.92,
                  1.055 * pow(max(light, 1e-6), 1.0 / 2.4) - 0.055);
}

float3 decoded(float3 color) {
    return select(color <= 0.04045, color / 12.92,
                  pow(max((color + 0.055) / 1.055, 1e-6), 2.4));
}

float3 looked_up(float3 color) {
    const float size = constants.bloom_texel.z;
    const float blue = color.b * (size - 1.0);
    const float low = min(floor(blue), size - 1.0);
    const float high = min(low + 1.0, size - 1.0);
    const float across = (color.r * (size - 1.0) + 0.5) / (size * size);
    const float down = (color.g * (size - 1.0) + 0.5) / size;
    const float3 from = color_table.SampleLevel(float2(across + low / size, down), 0.0).rgb;
    const float3 to = color_table.SampleLevel(float2(across + high / size, down), 0.0).rgb;
    return lerp(from, to, blue - low);
}

// The picture as the scene's color grading has it: from linear colors from 0 to 1 to the same.
float3 graded(float3 light) {
    float3 color = encoded(light);
    // The dark, the bright and then the middle, as film graders name them: lift, gain and gamma.
    color = color * constants.gain_table.rgb + constants.lift_contrast.rgb * (1.0 - color);
    color = pow(max(color, 1e-6), constants.gamma_saturation.rgb);
    color = (color - 0.5) * constants.lift_contrast.w + 0.5;
    const float gray = dot(color, float3(0.2126, 0.7152, 0.0722));
    color = saturate(gray + (color - gray) * constants.gamma_saturation.w);
    if (constants.gain_table.w > 0.0) {
        color = lerp(color, looked_up(color), constants.gain_table.w);
    }
    return decoded(color);
}
#endif

#if defined(DREAM_HD)
float4 shown(float3 light) {
    return float4(constants.settings.w > 0.5 ? encoded(light) : light, 1.0);
}
#endif

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    float3 color = scene.Sample(input.uv).rgb;
    if (constants.settings.z > 0.0) {
        // Already blurred as it was added up, so one filtered read is smooth enough, and reading
        // more at every pixel of the window costs phones too much.
        color += bloom_tap(input.uv, float2(0.0, 0.0)) * constants.settings.z;
    }
    color *= constants.settings.x;
#if defined(DREAM_HD)
    const bool grades = constants.balance.w > 0.5;
    if (grades) {
        color *= constants.balance.rgb;
    }
#endif
    const float3 mapped = constants.settings.y > 0.5 ? pbr_neutral(color) : color;
#if defined(DREAM_HD)
    if (grades) {
        return shown(graded(saturate(mapped)));
    }
    return shown(saturate(mapped));
#else
    return float4(saturate(mapped), 1.0);
#endif
}
