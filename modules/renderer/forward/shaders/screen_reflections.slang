// Reflections of what is on screen (ADR 0188), as 'forward_hd' draws them. Not a shader of its own.
// The scene's pass follows what a smooth surface mirrors through the last frame's picture, whose
// opacity is how far away each pixel was, until it goes behind something.

// What hd_last_scene.slang left. Texture slot 14.
[[vk::binding(20, 0)]]
Sampler2D last_scene : register(t18) : register(s14);

// After the rooms', in the lights' texture: the last frame's view-projection as columns; then
// whether to follow reflections through it, the frame's place in the noise's cycle, how far to look,
// in meters, and whether there is one; then the picture's size. With rays (ADR 0202), 97 texels more
// follow, as ray_light.slang has them.
static const int k_last_scene_texel = k_first_room + k_most_rooms * k_texels_per_room;
static const int k_reflection_steps = 24;
// Rougher than the second, nothing is followed, and between them it fades.
static const float2 k_reflecting_roughness = float2(0.25, 0.45);

// Where a place was on the last screen, and how far from its camera.
float3 on_last_screen(float3 place, float4 across, float4 up, float4 along, float4 origin) {
    const float4 clip = across * place.x + up * place.y + along * place.z + origin;
    const float w = max(clip.w, 1e-4);
    return float3(clip.x / w * 0.5 + 0.5, 0.5 - clip.y / w * 0.5, clip.w);
}

// The light, and how sure it is, from 0 to 1.
float4 screen_reflection(float3 position, float3 geometric, float3 to_camera, float3 way,
                         float roughness, float2 pixel) {
    float4 found = float4(0.0, 0.0, 0.0, 0.0);
    const float4 setup = light_texel(k_last_scene_texel + 4);
    const bool may =
        roughness < k_reflecting_roughness.y && light_texel(0).y > 1.5 && setup.x > 0.5;
    const float4 across = light_texel(k_last_scene_texel);
    const float4 up = light_texel(k_last_scene_texel + 1);
    const float4 along = light_texel(k_last_scene_texel + 2);
    const float4 origin = light_texel(k_last_scene_texel + 3);
    const float2 size = light_texel(k_last_scene_texel + 5).xy;
    const float3 start = position + geometric * 0.02;
    // Jimenez's interleaved gradient noise, which anti-aliasing smooths best.
    const float noise =
        frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))) + setup.y);

    float before = 0.0;
    for (int step = 0; may && step < k_reflection_steps; ++step) {
        const float share = (float(step) + 0.3 + 0.7 * noise) / float(k_reflection_steps);
        const float now = setup.z * share * share;
        const float3 there = on_last_screen(start + way * now, across, up, along, origin);
        if (there.z <= 0.05 || any(there.xy <= 0.0) || any(there.xy >= 1.0)) {
            break;
        }
        const float2 middle = (floor(there.xy * size) + 0.5) / size;
        const float behind = there.z - last_scene.SampleLevel(middle, 0.0).a;
        // Farther behind, it passes what is there.
        if (behind > 0.0 && behind < 0.1 + (now - before) * 1.5) {
            float near = before;
            float far = now;
            float3 met = there;
            for (int halving = 0; halving < 5; ++halving) {
                const float between = (near + far) * 0.5;
                const float3 at = on_last_screen(start + way * between, across, up, along, origin);
                const float2 texel = (floor(at.xy * size) + 0.5) / size;
                if (at.z > last_scene.SampleLevel(texel, 0.0).a) {
                    far = between;
                    met = at;
                } else {
                    near = between;
                }
            }
            const float4 seen = last_scene.SampleLevel(met.xy, 0.0);
            const float2 edge = saturate(min(met.xy, 1.0 - met.xy) * 10.0);
            const float smooth_enough =
                saturate((k_reflecting_roughness.y - roughness) /
                         (k_reflecting_roughness.y - k_reflecting_roughness.x));
            // What comes back toward the camera would show its far side, which isn't on screen.
            const float away = saturate(1.0 - 3.0 * dot(way, to_camera));
            const float sure = edge.x * edge.y * smooth_enough * away *
                               saturate((1.0 - share) * 5.0) *
                               saturate(2.0 - abs(met.z - seen.a) / 0.15);
            found = float4(clamp(seen.rgb, 0.0, 100.0), sure);
            break;
        }
        before = now;
    }
    return found;
}
