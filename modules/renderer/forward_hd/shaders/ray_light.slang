// The light that comes back along a ray (ADR 0202): of what it hits, or of the surroundings. Included
// after ray_hits.slang and scene_uniforms.slang; not a shader of its own.

// The lights' texture, as forward_renderer.cpp lays it out. Texture slot 9 here, as slot 1 has the
// scene's depth.
[[vk::binding(15, 0)]]
Texture2D<float4> light_data : register(t13);
static const uint k_light_texture_width = 256;

float4 light_texel(uint index) {
    return light_data.Load(int3(index % k_light_texture_width, index / k_light_texture_width, 0));
}

#include "../../forward/shaders/environment.slang"
#include "../../forward/shaders/room_light.slang"
#include "../../forward/shaders/screen_reflections.slang"

// After the last scene's: how many lamps, then three texels each. The first is its position and
// range; the second its color, and a spot's outer angle's cosine, or -2; the third a spot's
// direction, and its inner angle's cosine.
static const int k_first_ray_lamp = k_last_scene_texel + 6;
static const int k_most_ray_lamps = 32;

float brightness(float3 color) {
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// A number from 0 to 1 for each pixel, two at a time, that fill the square evenly over the frames.
float2 ray_noise(uint2 pixel, uint which) {
    uint3 v = uint3(pixel, which) * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    return frac(float2(v.xy & 0xFFFFFFu) / 16777216.0 +
                screen.bounces.w * float2(0.7548776662, 0.5698402910));
}

// Where a pixel comes along a Hilbert curve through a square of 256 by 256, on which those close
// together have numbers close together.
uint along_curve(uint2 pixel) {
    pixel &= 255u;
    uint index = 0u;
    for (uint side = 128u; side > 0u; side >>= 1) {
        const uint2 half = uint2((pixel.x & side) != 0u ? 1u : 0u, (pixel.y & side) != 0u ? 1u : 0u);
        index += side * side * ((3u * half.x) ^ half.y);
        if (half.y == 0u) {
            if (half.x == 1u) {
                pixel = 255u - pixel;
            }
            pixel = pixel.yx;
        }
    }
    return index;
}

// As ray_noise, but even over any patch of pixels too, not only over time: what the smoothing blends
// then has all kinds of directions in it, and keeps far less noise. `turn` counts a pixel's rays.
float2 even_noise(uint2 pixel, uint turn) {
    const uint at = along_curve(pixel);
    // Roberts' sequence along the curve, and his one for four numbers over time, in 32-bit fractions.
    const uint2 value = at * uint2(3242174889u, 2447445413u) + turn * uint2(3679390609u, 3152041523u);
    return float2(value >> 8u) / 16777216.0;
}

// Around a normal, more of them near it, as a matte surface gathers light.
float3 scattered(float3 normal, float2 noise) {
    float3 right;
    float3 up;
    axes_across(normal, right, up);
    const float away = sqrt(noise.x);
    const float angle = noise.y * k_two_pi;
    return normalize(right * (away * cos(angle)) + up * (away * sin(angle)) +
                     normal * sqrt(max(1.0 - noise.x, 0.0)));
}

// What comes from where nothing is, as blurred as a surface this rough mirrors it.
float3 surroundings(float3 way, float roughness) {
    if (frame.environment.x <= 0.0) {
        const float ambient = frame.light_color_and_ambient.a;
        return float3(ambient, ambient, ambient);
    }
    return environment_light(way, frame.environment.zw,
                             roughness * (frame.environment.y - 1.0)) *
           frame.environment.x;
}

// What the last frame showed of a place, and how sure it is, from 0 to 1.
float4 shown_before(float3 place) {
    if (light_texel(k_last_scene_texel + 4).w < 0.5) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float3 there =
        on_last_screen(place, light_texel(k_last_scene_texel), light_texel(k_last_scene_texel + 1),
                       light_texel(k_last_scene_texel + 2), light_texel(k_last_scene_texel + 3));
    if (there.z <= 0.05 || any(there.xy <= 0.0) || any(there.xy >= 1.0)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 size = light_texel(k_last_scene_texel + 5).xy;
    const float4 seen = last_scene.SampleLevel((floor(there.xy * size) + 0.5) / size, 0.0);
    const float2 edge = saturate(min(there.xy, 1.0 - there.xy) * 12.0);
    const float fits = saturate(2.0 - abs(there.z - seen.a) / (0.01 + there.z * 0.01));
    return float4(clamp(seen.rgb, 0.0, 100.0), edge.x * edge.y * fits);
}

// What one lamp gives a point, whatever is between.
float3 lamp_light(int lamp, float3 position, float3 normal, out float3 toward) {
    const float4 position_range = light_texel(k_first_ray_lamp + 1 + lamp * 3);
    const float4 color_outer = light_texel(k_first_ray_lamp + 2 + lamp * 3);
    toward = position_range.xyz - position;
    const float distance2 = max(dot(toward, toward), 1e-4);
    const float range2 = position_range.w * position_range.w;
    const float facing = dot(normal, toward) * rsqrt(distance2);
    if (distance2 >= range2 || facing <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    const float ratio = distance2 / range2;
    const float window = saturate(1.0 - ratio * ratio);
    float falloff = window * window / distance2 * facing;
    if (color_outer.w > -1.5) {
        const float4 direction_inner = light_texel(k_first_ray_lamp + 3 + lamp * 3);
        falloff *= smoothstep(color_outer.w, max(direction_inner.w, color_outer.w + 1e-4),
                              dot(-toward * rsqrt(distance2), direction_inner.xyz));
    }
    return color_outer.rgb * falloff;
}

// What the lamps give a point that they reach. One ray goes to each of `tries` lamps, brighter ones
// more often, which gives the same on average as one to every lamp.
float3 lamps_light(float3 position, float3 normal, float3 from, int tries, float noise) {
    const int count = min(int(light_texel(k_first_ray_lamp).x + 0.5), k_most_ray_lamps);
    float total = 0.0;
    float3 toward;
    for (int lamp = 0; lamp < count; ++lamp) {
        total += brightness(lamp_light(lamp, position, normal, toward));
    }
    float3 sum = float3(0.0, 0.0, 0.0);
    if (total <= 1e-5) {
        return sum;
    }
    for (int index = 0; index < tries; ++index) {
        float left = (float(index) + noise) / float(tries) * total;
        for (int lamp = 0; lamp < count; ++lamp) {
            const float3 light = lamp_light(lamp, position, normal, toward);
            const float share = brightness(light);
            left -= share;
            if (share > 0.0 && left <= 0.0) {
                // What is as near the lamp as its bulb casts no shadow, as in the shadow maps.
                const float range = light_texel(k_first_ray_lamp + 1 + lamp * 3).w;
                const float skipped = max(clamp(range * 0.005, 0.02, 0.1), screen.rays.y);
                const float distance = length(toward);
                if (reaches(from, toward / distance, max(distance - skipped, 0.0))) {
                    sum += light * (total / share);
                }
                break;
            }
        }
    }
    return sum / float(tries);
}

// The light that leaves what a ray met, back along it. `tries` is how many lamps it looks at.
float3 light_from(RayHit hit, float3 way, int tries, float2 noise, float2 more_noise) {
    const float4 before = shown_before(hit.position);
    if (before.a >= 0.999) {
        return before.rgb;
    }
    const float3 from = off_surface(hit.position, hit.facing, hit.distance);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), hit.base_color, hit.metallic);
    const float3 diffuse = hit.base_color * (1.0 - hit.metallic);

    float3 direct = float3(0.0, 0.0, 0.0);
    const float3 to_sun = frame.direction_to_light.xyz;
    const float facing = dot(hit.normal, to_sun);
    if (facing > 0.0 && dot(hit.facing, to_sun) > 0.0 &&
        brightness(frame.light_color_and_ambient.rgb) > 0.0 && reaches(from, to_sun, 10000.0)) {
        direct = frame.light_color_and_ambient.rgb * facing;
    }
    direct += lamps_light(hit.position, hit.normal, from, tries, noise.x);

    // From all around: the room's light where there is some; elsewhere the surroundings', where one
    // more ray gets out to them.
    const float3 mirrored_way = reflect(way, hit.normal);
    const RoomLight room =
        room_light(hit.position, hit.facing, hit.normal, mirrored_way, hit.roughness);
    float3 around = room.matte;
    float3 mirrored = room.mirrored;
    if (room.matte_share < 1.0 || room.mirrored_share < 1.0) {
        const float3 out_way = scattered(hit.normal, more_noise);
        if (dot(out_way, hit.facing) > 0.0 && reaches(from, out_way, 1000.0)) {
            around += surroundings(out_way, 0.7) * (1.0 - room.matte_share);
            mirrored +=
                surroundings(mirrored_way, hit.roughness) * (1.0 - room.mirrored_share);
        }
    }
    // Metals, which have no matte light, give some of what falls on them for their highlights.
    const float3 shaded = diffuse * (direct + around) +
                          f0 * (mirrored + direct * hit.metallic * hit.roughness) + hit.emissive;
    return lerp(shaded, before.rgb, before.a);
}
