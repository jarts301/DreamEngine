// Where a surface was a frame ago, for what adds up rays over the frames (ADR 0202). Included after
// ray_light.slang; not a shader of its own.

// What the frames before added up to, with how many in w. Texture slot 8.
[[vk::binding(14, 0)]]
Texture2D<float4> history : register(t12);

// The history at a place on the last screen, of only the texels around it that showed the same
// surface, `distance` from the last camera; w is 0 where there are none. `scale` is how many of the
// scene's texels the history's are apart.
float4 history_at(float2 uv, float distance, int scale) {
    if (screen.temporal.y < 0.5 || light_texel(k_last_scene_texel + 4).w < 0.5 ||
        any(uv <= 0.0) || any(uv >= 1.0)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    uint width;
    uint height;
    history.GetDimensions(width, height);
    const int2 last = int2(width, height) - 1;
    // Each of its texels shows the scene's first of `scale`.
    const float2 at = (uv * screen.size.xy - 0.5) / float(scale);
    const int2 low = int2(floor(at));
    const float2 share = at - float2(low);
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    float total = 0.0;
    for (int corner = 0; corner < 4; ++corner) {
        const int2 more = int2(corner & 1, corner >> 1);
        const int2 texel = low + more;
        if (any(texel < 0) || any(texel > last)) {
            continue;
        }
        const float2 near = lerp(1.0 - share, share, float2(more));
        const int2 whole = min(texel * scale, int2(screen.size.xy) - 1);
#if defined(DREAM_SPIRV)
        const float was = last_scene.Load(int3(whole, 0)).a;
#else
        // The same texel: Slang writes HLSL that isn't valid for Load with a sampler beside it.
        const float was =
            last_scene.SampleLevel((float2(whole) + 0.5) / screen.size.xy, 0.0).a;
#endif
        const float4 kept = history.Load(int3(texel, 0));
        if (abs(was - distance) > 0.03 + distance * 0.04 || kept.a <= 0.0) {
            continue;
        }
        const float weight = near.x * near.y + 1e-4;
        sum += kept * weight;
        total += weight;
    }
    return total > 0.01 ? sum / total : float4(0.0, 0.0, 0.0, 0.0);
}

// Where a place that stands still was on the last screen.
float3 was_at(float3 place) {
    return on_last_screen(place, light_texel(k_last_scene_texel),
                          light_texel(k_last_scene_texel + 1), light_texel(k_last_scene_texel + 2),
                          light_texel(k_last_scene_texel + 3));
}
