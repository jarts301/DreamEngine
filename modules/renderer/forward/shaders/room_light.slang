// Light worked out for rooms beforehand (ADR 0187), as 'forward_hd' draws it: points in a grid that
// know what light comes to them, and a picture of the room from its middle for reflections. Not a
// shader of its own. renderer/baked_light.h says how the texture is laid out, and
// forward_renderer.cpp puts what is known of each room after the lights in their texture.

// Texture slot 13.
[[vk::binding(19, 0)]]
Sampler2D baked_light : register(t17) : register(s13);

static const int k_first_room = 1283;
static const int k_texels_per_room = 7;
static const int k_most_rooms = 16;

// The light all around a surface, in a room, and how much of it the rooms there tell of.
struct RoomLight {
    float3 matte;
    float matte_share;
    float3 mirrored;
    float mirrored_share;
};

float4 baked_at(float2 texel, float rows) {
    return baked_light.SampleLevel(texel / float2(512.0, rows), 0.0);
}

// As light_baker::unfold.
float2 unfolded_way(float3 way) {
    const float3 d = way / (abs(way.x) + abs(way.y) + abs(way.z));
    float2 p = d.xy;
    if (d.z < 0.0) {
        p = float2((1.0 - abs(d.y)) * (d.x >= 0.0 ? 1.0 : -1.0),
                   (1.0 - abs(d.x)) * (d.y >= 0.0 ? 1.0 : -1.0));
    }
    return p * 0.5 + 0.5;
}

// What a white matte surface at `place`, in the room, gives off: from the eight points around it,
// less from those that can't see it, after Majercik and others, "Dynamic Diffuse Global
// Illumination with Ray-Traced Irradiance Fields" (2019).
float3 points_light(float3 place, float3 geometric, float3 normal, float3 half_grid, int3 counts,
                    float first_row, float rows) {
    const float3 apart = 2.0 * half_grid / float3(counts - 1);
    const float3 from = place + geometric * (0.25 * min(apart.x, min(apart.y, apart.z)));
    const float3 at = clamp((from + half_grid) / apart, float3(0.0, 0.0, 0.0), float3(counts - 1));
    const int3 low = min(int3(at), counts - 2);
    const float3 share = at - float3(low);
    float3 sum = float3(0.0, 0.0, 0.0);
    float total = 0.0;
    for (int corner = 0; corner < 8; ++corner) {
        const int3 more = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
        const float3 near = lerp(1.0 - share, share, float3(more));
        float weight = near.x * near.y * near.z;
        if (weight < 0.0005) {
            continue;
        }
        const int3 which = low + more;
        const uint index = uint(which.x + counts.x * (which.y + counts.y * which.z));
        const float2 tile = float2(float((index % 64u) * 8u), first_row + float((index / 64u) * 9u));
        const float3 point = float3(which) * apart - half_grid;

        // Behind the surface, it says little of what is before it.
        const float facing = dot(normalize(point - place + float3(1e-5, 0.0, 0.0)), geometric);
        weight *= (facing * 0.5 + 0.5) * (facing * 0.5 + 0.5) + 0.05;
        // Farther than the point sees that way, something is between.
        const float3 way = from - point;
        const float distance = length(way);
        if (distance > 1e-3) {
            const float2 seen =
                baked_at(tile + 1.0 + unfolded_way(way / distance) * 6.0, rows).xy;
            const float past = distance - seen.x;
            if (past > 0.0) {
                const float varies = max(seen.y - seen.x * seen.x, 0.004);
                const float likely = varies / (varies + past * past);
                weight *= max(likely * likely * likely, 0.01);
            }
        }
        const float4 all = baked_at(tile + float2(0.5, 8.5), rows);
        weight *= all.w;
        const float3 light = all.rgb + baked_at(tile + float2(1.5, 8.5), rows).rgb * normal.x +
                             baked_at(tile + float2(2.5, 8.5), rows).rgb * normal.y +
                             baked_at(tile + float2(3.5, 8.5), rows).rgb * normal.z;
        sum += max(light, 0.0) * weight;
        total += weight;
    }
    return sum / max(total, 1e-12);
}

float3 picture_level(float3 way, int level, float first_row, float rows) {
    const float2 uv = environment_uv(way, float2(1.0, 0.0));
    const float2 size = float2(float(256 >> level), float(128 >> level));
    const float left = float(512 - (512 >> level) + 2 * level);
    return baked_at(float2(left + 1.0, first_row + 1.0) + uv * size, rows).rgb;
}

// What a surface at `place` mirrors: the room's picture was seen from `eye`, so the way is turned
// to where it meets the room's walls.
float3 picture_light(float3 place, float3 way, float3 half_size, float3 eye, float roughness,
                     float first_row, float rows) {
    const float3 safe = float3(abs(way.x) > 1e-5 ? way.x : 1e-5, abs(way.y) > 1e-5 ? way.y : 1e-5,
                               abs(way.z) > 1e-5 ? way.z : 1e-5);
    const float3 far = max((half_size - place) / safe, (-half_size - place) / safe);
    const float3 met = place + way * max(min(far.x, min(far.y, far.z)), 0.0);
    const float3 turned = met - eye;
    const float level = saturate(roughness) * 4.0;
    const int low = min(int(level), 3);
    return lerp(picture_level(turned, low, first_row, rows),
                picture_level(turned, low + 1, first_row, rows), level - float(low));
}

RoomLight room_light(float3 position, float3 geometric, float3 normal, float3 reflected,
                     float roughness) {
    RoomLight result;
    result.matte = float3(0.0, 0.0, 0.0);
    result.matte_share = 0.0;
    result.mirrored = float3(0.0, 0.0, 0.0);
    result.mirrored_share = 0.0;
    // Without the lights' texture, the slot reads as white.
    if (light_texel(0).y < 1.5) {
        return result;
    }
    const int rooms = min(int(light_texel(2).w + 0.5), k_most_rooms);
    for (int room = 0; room < rooms; ++room) {
        const int first = k_first_room + room * k_texels_per_room;
        const float4 x = light_texel(first);
        const float4 y = light_texel(first + 1);
        const float4 z = light_texel(first + 2);
        const float4 half_and_fade = light_texel(first + 3);
        const float3 place = float3(dot(x.xyz, position) + x.w, dot(y.xyz, position) + y.w,
                                    dot(z.xyz, position) + z.w);
        const float3 outside = abs(place) - half_and_fade.xyz;
        const float farthest = max(max(outside.x, max(outside.y, outside.z)), 0.0);
        if (farthest >= half_and_fade.w) {
            continue;
        }
        // What looks away from the room, such as the other side of its wall, isn't lit by it.
        const float3 inside =
            float3(dot(x.xyz, geometric), dot(y.xyz, geometric), dot(z.xyz, geometric));
        const float away = max(dot(inside, max(outside, 0.0) * sign(place)), 0.0);
        // In full to half of the fade, so that two rooms leave no gap in the doorway between them.
        const float share = saturate(2.0 - 2.0 * farthest / half_and_fade.w) *
                            (1.0 - saturate(away * 2.0 / max(farthest, 1e-4)) *
                                       saturate(farthest * 50.0));
        if (share <= 0.0) {
            continue;
        }
        const float4 grid = light_texel(first + 4);
        const float4 more = light_texel(first + 5);
        if (more.x >= 0.0) {
            const float3 tilted =
                float3(dot(x.xyz, normal), dot(y.xyz, normal), dot(z.xyz, normal));
            result.matte +=
                points_light(place, inside, tilted, half_and_fade.xyz - grid.w,
                             int3(grid.xyz + 0.5), more.x, more.w) *
                (more.z * share);
            result.matte_share += share;
        }
        if (more.y >= 0.0) {
            const float3 way =
                float3(dot(x.xyz, reflected), dot(y.xyz, reflected), dot(z.xyz, reflected));
            result.mirrored += picture_light(place, way, half_and_fade.xyz,
                                             light_texel(first + 6).xyz, roughness, more.y, more.w) *
                               (more.z * share);
            result.mirrored_share += share;
        }
    }
    const float matte = max(result.matte_share, 1.0);
    const float mirrored = max(result.mirrored_share, 1.0);
    result.matte /= matte;
    result.matte_share /= matte;
    result.mirrored /= mirrored;
    result.mirrored_share /= mirrored;
    return result;
}
