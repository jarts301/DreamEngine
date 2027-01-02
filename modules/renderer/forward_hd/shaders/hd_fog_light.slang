// The light in the fog, for the 'forward_hd' renderer (ADR 0164): for each box of the view, what
// color its fog is, lit by the sun and the lamps through their shadows and patterns, and in w how
// thick it is. Each frame looks at another place in each box and adds that to the frames before,
// looked up where the box was then, so 64 slices look smooth.

#define DREAM_HD 1

#include "fog_volume.slang"
#include "fog_boxes.slang"
#include "fog_patches.slang"
#include "../../forward/shaders/fog.slang"

[[vk::binding(3, 0)]]
Sampler2DShadow shadow_map : register(t2) : register(s2);

[[vk::binding(2, 0)]]
Texture2D<float4> light_data : register(t1);
static const uint k_light_texture_width = 256;

#include "../../forward/shaders/shadows.slang"

// How much of the light that goes one way the fog sends another, whose directions' cosine is given:
// Henyey and Greenstein's, against sending it every way alike.
float sent(float cosine) {
    const float g = fog.scattering.y;
    const float d = max(1.0 + g * g - 2.0 * g * cosine, 1e-4);
    return (1.0 - g * g) / (d * sqrt(d));
}

// The lamps' light at a point of the fog, sent toward the camera. As forward.slang's add_lights,
// without a surface. `clip` is where the point is on screen, from -1 to 1, `depth` how far along the
// view, `view` the way to it, and `size` about how large its box is, which keeps a lamp inside a box
// from filling it with the light there is right beside the lamp.
float3 lamps(float3 world_position, float2 clip, float depth, float3 view, float size) {
    const float4 counts = light_texel(0);
    if (counts.x < 0.5) {
        return float3(0.0, 0.0, 0.0);
    }
    const float4 setup = light_texel(1);
    const uint tiles_x = uint(counts.y + 0.5);
    const uint tiles_y = uint(counts.z + 0.5);
    const uint slices = uint(counts.w + 0.5);
    const uint x = min(uint(saturate(clip.x * 0.5 + 0.5) * float(tiles_x)), tiles_x - 1);
    const uint y = min(uint(saturate(clip.y * 0.5 + 0.5) * float(tiles_y)), tiles_y - 1);
    const uint z = min(uint(log(max(depth, setup.x) / setup.x) * setup.y), slices - 1);
    const uint cluster = (z * tiles_y + y) * tiles_x + x;
    const float4 entry = light_texel(uint(setup.z + 0.5) + cluster / 2);
    const float2 list = (cluster % 2) == 0 ? entry.xy : entry.zw;
    const uint first = uint(list.x + 0.5);
    const uint count = uint(list.y + 0.5);
    const uint index_start = uint(setup.w + 0.5);

    float3 sum = float3(0.0, 0.0, 0.0);
    for (uint item = 0; item < count; ++item) {
        const uint slot = first + item;
        const float4 packed = light_texel(index_start + slot / 4);
        const uint lane = slot % 4;
        const float2 pair = lane < 2 ? packed.xy : packed.zw;
        const uint base = 3 + uint(((lane % 2) == 0 ? pair.x : pair.y) + 0.5) * 5;
        const float4 position_range = light_texel(base);
        const float3 offset = position_range.xyz - world_position;
        const float distance2 = dot(offset, offset);
        const float range = position_range.w;
        if (distance2 >= range * range) {
            continue;
        }
        const float4 color_type = light_texel(base + 1);
        const float3 direction = offset * rsqrt(max(distance2, 1e-8));
        const float ratio = distance2 / (range * range);
        const float window = saturate(1.0 - ratio * ratio);
        float falloff = window * window / max(distance2, size * size);
        const float4 inner_shadow = light_texel(base + 3);
        const bool spot = color_type.w > 0.5;
        float3 spot_direction = float3(0.0, 0.0, 0.0);
        float3 shone = float3(1.0, 1.0, 1.0);
        if (spot) {
            const float4 direction_outer = light_texel(base + 2);
            spot_direction = direction_outer.xyz;
            falloff *= smoothstep(direction_outer.w, inner_shadow.x,
                                  dot(-direction, direction_outer.xyz));
            if (falloff <= 0.0) {
                continue;
            }
            shone = light_pattern(inner_shadow.w, spot_direction, direction_outer.w, -offset);
        }
        if (inner_shadow.y > 0.5) {
            falloff *= light_shadow(light_texel(base + 4), !spot, spot_direction, position_range,
                                    world_position, float3(0.0, 0.0, 0.0), sqrt(distance2), 0.0);
        }
        sum += color_type.rgb * shone * (falloff * sent(dot(direction, view)));
    }
    return sum;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float3 box = box_at(input.uv);
    const float reach = fog.forward.w;
    const float2 uv = (box.xy + 0.5 + fog.place.xy) / k_fog_boxes;
    const float depth = fog_slice_to_depth(box.z + 0.5 + fog.place.z, reach);
    const float3 ray = ray_through(uv);
    const float3 along = ray * depth;
    const float3 world = frame.camera_position.xyz + along;
    const float3 view = normalize(ray);

    // How thick it is here, thinning with height, and clear up to where it starts.
    const float near = fog_slice_to_depth(box.z, reach);
    const float far = fog_slice_to_depth(box.z + 1.0, reach);
    const float per_meter = length(ray);
    const float started = saturate((far * per_meter - fog_shape().y) /
                                   max((far - near) * per_meter, 1e-5));
    const float even =
        fog_shape().x * exp(-clamp(along.y * fog_shape().z, -60.0, 60.0)) * started;
    const float own = even > 0.0 ? even * gathered(world, fog.drift, fog.gathers.x) : 0.0;

    // Its own color, and what it is given toward the sun, in the sun's light; then what it catches
    // of the lights. A light of 1 makes a white matte surface shine as 1, by which fog that sends
    // all of it on, every way alike, shines a quarter as much.
    const float sun = sunlight(world, float3(0.0, 0.0, 0.0), float2(0.0, 0.0));
    float3 light = fog_color().rgb + (fog_light(view) - fog_color().rgb) * sun;
    float density = own;
    if (fog.gathers.y > 0.5) {
        const float4 both = with_patches(float4(light * own, own), world);
        light = both.rgb / max(both.w, 1e-6);
        density = both.w;
    }
    const float strength = fog.scattering.x * 0.25;
    light += frame.light_color_and_ambient.rgb *
             (sun * strength * sent(dot(frame.direction_to_light.xyz, view)));
    if (fog.scattering.z > 0.5) {
        const float size = max((far - near) * 0.5, depth * 0.01) + 0.05;
        light += lamps(world, float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0), depth, view, size) *
                 strength;
    }
    // Fog that thins with height is thicker than the texture can hold far under the ground. It would
    // be infinite there, and blended with the frames before, no number at all, a box nearer each
    // frame. At 1000 a meter nothing shows through a box either.
    float4 now = float4(min(light, 1000.0), min(density, 1000.0));

    // The middle of the box, where it was a frame ago.
    const float middle = fog_slice_to_depth(box.z + 0.5, reach);
    const float3 there =
        frame.camera_position.xyz + ray_through((box.xy + 0.5) / k_fog_boxes) * middle;
    const float4 last = fog.world_to_last[0] * there.x + fog.world_to_last[1] * there.y +
                        fog.world_to_last[2] * there.z + fog.world_to_last[3];
    if (fog.place.w > 0.0 && last.w > 0.0) {
        const float2 last_uv = float2(0.5, -0.5) * (last.xy / last.w) + 0.5;
        const float slice = fog_depth_to_slice(last.w, reach) - 0.5;
        if (all(last_uv >= 0.0) && all(last_uv <= 1.0) && last.w <= reach) {
            const float low = clamp(floor(slice), 0.0, k_fog_slices - 1.0);
            const float high = min(low + 1.0, k_fog_slices - 1.0);
            const float4 before = lerp(fog_slice(last_uv, low), fog_slice(last_uv, high),
                                       saturate(slice - low));
            now = lerp(now, before, fog.place.w);
        }
    }
    return now;
}
