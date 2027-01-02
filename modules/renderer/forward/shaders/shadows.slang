// How much light reaches a point through the shadow map, from the sun (ADR 0029) and from spot and
// point lights (ADR 0059, 0060), and the lights' texture (ADR 0037). Not a shader of its own: it is
// included where `frame`, `shadow_map` and `light_data` are declared, by forward.slang, and by the
// 'forward_hd' renderer's fog (ADR 0164).

// Whether the shadow sampler compares only the nearest texel, for the shader to filter (ADR 0081):
// a specialization constant the Vulkan device sets where the GPU filters no depth format, as
// Xclipse GPUs don't, fixed when the pipeline is made, so GPUs that filter compile the gather
// away; on a Mali GPU, merely carrying it cost about half again a frame's time. OpenGL and OpenGL
// ES, cross-compiled from SPIR-V, keep its default, as do Direct3D and Metal.
#if defined(DREAM_SPIRV)
[[vk::constant_id(0)]]
const bool k_shadows_unfiltered = false;
#else
static const bool k_shadows_unfiltered = false;
#endif

// One filtered comparison of the shadow map at `at`: the four texels around it compared and blended
// by how near each is. Where the device compares only the nearest texel, the four are gathered and
// blended here (ADR 0081).
float compare_shadow(float2 at, float reference) {
    if (!k_shadows_unfiltered) {
        return shadow_map.SampleCmpLevelZero(at, reference);
    }
    const float2 texels = at / frame.shadow_settings.yw - 0.5;
    const float2 base = floor(texels);
    const float2 along = texels - base;
    // At the corner the four texels share: x and y are the lower row, left and right; z and w
    // the upper, right and left.
    const float4 lit = shadow_map.GatherCmp((base + 1.0) * frame.shadow_settings.yw, reference);
    return lerp(lerp(lit.w, lit.z, along.x), lerp(lit.x, lit.y, along.x), along.y);
}

// How much light reaches a point by one square of the shadow map, whose top left is `corner`
// texels in and which is `size` texels across, from `samples` filtered comparisons around `uv`,
// staying inside the square: 9, a texel apart; 4, half a texel apart, each a 2x2 comparison of its
// own, so they cover as much; or 1 (ADR 0062). 1 lit, 0 in shadow, and between at the edges.
float filtered_shadow(float2 uv, float reference, float2 corner, float size, int samples) {
    const float2 texel = frame.shadow_settings.yw;
    const float2 low = corner * texel + texel * 1.5;
    const float2 high = (corner + size) * texel - texel * 1.5;
    float lit = 0.0;
    if (samples >= 9) {
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                const float2 at = clamp(uv + float2(x, y) * texel, low, high);
                lit += compare_shadow(at, reference);
            }
        }
        lit /= 9.0;
    } else if (samples >= 4) {
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                const float2 at = clamp(uv + (float2(x, y) - 0.5) * texel, low, high);
                lit += compare_shadow(at, reference);
            }
        }
        lit *= 0.25;
    } else {
        lit = compare_shadow(clamp(uv, low, high), reference);
    }
    return lit;
}

// How many filtered samples a pixel takes of the sun's shadow or of a spot or point light's: 9, 4
// or 1, kept in the sun's direction's spare component, the lights' count and 16 times the sun's
// (ADR 0062, 0077).
int shadow_samples(bool lights) {
    const uint both = uint(frame.direction_to_light.w + 0.5);
#if defined(DREAM_HD)
    // Above both is which images of the screen there are to read.
    return int(lights ? both % 16 : (both / 16) % 16);
#else
    return int(lights ? both % 16 : both / 16);
#endif
}

// How much of the sun reaches a point by one cascade's part of the shadow map. The cascades lie
// side by side at its top left, two across and then two down.
float cascade_light(int cascade, float3 world_position, float3 normal) {
    // Moved a little along the normal, which keeps lit surfaces from shadowing themselves.
    const float3 moved = world_position + normal * frame.cascade_normal_offset[cascade];
    const int column = cascade * 4;
    const float4 clip = frame.cascade_columns[column] * moved.x +
                        frame.cascade_columns[column + 1] * moved.y +
                        frame.cascade_columns[column + 2] * moved.z + frame.cascade_columns[column + 3];
    // Clip space has +Y up and depth from 0 to 1, and a texture's first row is its top.
    const float3 position = clip.xyz / clip.w;
    const float2 uv = float2(position.x * 0.5 + 0.5, 0.5 - position.y * 0.5);
    if (position.z > 1.0) {
        return 1.0;
    }
    const float size = frame.shadow_settings.z;
    const uint place = uint(cascade);
    const float2 corner = float2(float(place % 2), float(place / 2)) * size;
    return filtered_shadow(uv, position.z - 0.0005, corner, size, shadow_samples(false));
}

// How much of the sun reaches a point: 1 lit, 0 in shadow, and between at the edges, in the nearest
// cascade that covers it, giving way to the next near the cascade's end. Past the last cascade, and
// without shadows, everything is lit. `pixel` is the point's on screen.
float sunlight(float3 world_position, float3 normal, float2 pixel) {
    const int count = int(frame.shadow_settings.x + 0.5);
    if (count == 0) {
        return 1.0;
    }
    const float depth = dot(world_position - frame.camera_position.xyz, frame.camera_forward.xyz);
    int cascade = -1;
    for (int index = 3; index >= 0; --index) {
        if (index < count && depth < frame.cascade_far[index]) {
            cascade = index;
        }
    }
    if (cascade < 0) {
        return 1.0;
    }
    // Over the last part of its range, each cascade gives way to the next, and the last to full
    // sunlight, so no line shows where one ends. camera_forward.w is how much of the range that is.
    // A pixel there reads one or the other, more often the next the further in it is, by a fixed
    // pattern across the screen: on a Mali GPU, reading both, and blending, cost every pixel more
    // than the step it smooths shows (ADR 0077).
    const float far = frame.cascade_far[cascade];
    const float near = cascade > 0 ? frame.cascade_far[cascade - 1] : 0.0;
    const float band = (far - near) * frame.camera_forward.w;
    int chosen = cascade;
    if (band > 0.0 && depth >= far - band) {
        // Interleaved gradient noise: thresholds that differ from each pixel to its neighbors.
        const float threshold =
            frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
        if (threshold < saturate((depth - (far - band)) / band)) {
            chosen = cascade + 1;
        }
    }
    if (chosen >= count) {
        return 1.0;
    }
    return cascade_light(chosen, world_position, normal);
}

#if !defined(DREAM_NO_LIGHT_DATA)
float4 light_texel(uint index) {
    return light_data.Load(int3(index % k_light_texture_width, index / k_light_texture_width, 0));
}
#endif

// How much of a spot or point light reaches a point by its shadow (ADR 0059, 0060). The view of
// it is worked out here from the light, as the renderer made it to draw the map: a square
// perspective from the light along `forward`, `focal` across, from near its position out to its
// range (ADR 0076), which reads one texel instead of five; on a Mali GPU every texel read here
// costs every pixel. `square` is the light's square of the shadow map: for
// a spot its corner and size in texels; for a point light, where its six squares start, one along
// each of +X, -X, +Y, -Y, +Z and -Z, of which the one the point lies along is read: their number
// among the map's point light squares, the top of their rows, and their size. `distance` is the
// point's from the light, and `offset` how far to move it along its normal for each meter.
float light_shadow(float4 square, bool point_light, float3 spot_direction, float4 position_range,
                   float3 world_position, float3 normal, float distance, float offset) {
    const float3 moved = world_position + normal * (offset * distance);
    const float3 away = moved - position_range.xyz;
    const float size = square.z;
    float3 forward = spot_direction;
    float2 corner = square.xy;
    if (point_light) {
        const float3 extent = abs(away);
        uint face;
        if (extent.x >= extent.y && extent.x >= extent.z) {
            face = away.x >= 0.0 ? 0 : 1;
            forward = float3(away.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
        } else if (extent.y >= extent.z) {
            face = away.y >= 0.0 ? 2 : 3;
            forward = float3(0.0, away.y >= 0.0 ? 1.0 : -1.0, 0.0);
        } else {
            face = away.z >= 0.0 ? 4 : 5;
            forward = float3(0.0, 0.0, away.z >= 0.0 ? 1.0 : -1.0);
        }
        // The squares fill the map's rows from the left, as many to a row as fit across it.
        const uint across = max(uint(1.0 / (frame.shadow_settings.y * size) + 0.5), 1);
        const uint index = uint(square.x + 0.5) + face;
        corner = float2(float(index % across) * size, square.y + float(index / across) * size);
    }
    const float depth = dot(forward, away);
    if (depth <= 0.0) {
        return 1.0;
    }
    // As core::look_at and core::perspective make the view, which the map is drawn with.
    const float3 up = abs(forward.y) > 0.99 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    const float3 right = normalize(cross(forward, up));
    const float3 view_up = cross(right, forward);
    const float far = max(position_range.w, 0.2);
    const float near = clamp(far * 0.005, 0.02, 0.1);
    const float2 across_view = float2(dot(right, away), dot(view_up, away)) * (square.w / depth);
    const float reference = far * (depth - near) / ((far - near) * depth);
    // Clip space has +Y up, and a texture's first row is its top.
    const float2 in_square = float2(across_view.x * 0.5 + 0.5, 0.5 - across_view.y * 0.5);
    const float2 uv = (corner + in_square * size) * frame.shadow_settings.yw;
    return filtered_shadow(uv, reference - 0.00002, corner, size,
                           shadow_samples(true));
}

#if defined(DREAM_HD)
// The pictures spot lights shine through (ADR 0165), four across and four down in one texture.
// Texture slot 11.
[[vk::binding(17, 0)]]
Sampler2D light_patterns : register(t15) : register(s11);

// What a spot light's pattern lets through toward a point `away` from the light. `packed` is the
// light's: 0 without a pattern, or else one more than its place in the texture, and in the fraction
// how far it is turned around `forward`, as a share of a full turn. The pattern fills the square
// around the cone's edge, whose cosine is `outer`.
float3 light_pattern(float packed, float3 forward, float outer, float3 away) {
    const float depth = dot(forward, away);
    if (packed < 0.5 || depth <= 0.0) {
        return float3(1.0, 1.0, 1.0);
    }
    const uint place = uint(packed) - 1;
    const float turn = frac(packed) * 6.2831853;
    // The same axes as light_shadow's.
    const float3 up = abs(forward.y) > 0.99 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    const float3 right = normalize(cross(forward, up));
    const float3 view_up = cross(right, forward);
    const float reach = depth * sqrt(max(1.0 - outer * outer, 1e-6)) / max(outer, 1e-3);
    const float2 flat_at = float2(dot(right, away), dot(view_up, away)) / max(reach, 1e-5);
    const float c = cos(turn);
    const float s = sin(turn);
    const float2 at = float2(c * flat_at.x + s * flat_at.y, c * flat_at.y - s * flat_at.x);
    // Kept half a texel inside, where its neighbors in the texture don't show.
    const float2 inside = clamp(float2(at.x * 0.5 + 0.5, 0.5 - at.y * 0.5), 0.5 / 256.0,
                                1.0 - 0.5 / 256.0);
    return light_patterns
        .SampleLevel((float2(float(place % 4), float(place / 4)) + inside) * 0.25, 0.0)
        .rgb;
}
#endif
