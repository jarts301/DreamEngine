// Shadows by rays, for the 'forward_hd' renderer where the graphics card traces them (ADR 0201): from
// what each pixel shows, a few rays go toward the sun and toward the two lamps whose shadows matter
// most, each to another place on the light, so that shadows are sharp where they start and softer
// farther on. Writes how much of the sun reaches the pixel in y, and of the lamps in z and w, with
// the noise of few rays, which hd_shadow_blur_rays.slang takes out.
//
// Only for Vulkan, as the name's ending says.

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"
#include "scene_uniforms.slang"

// hd_prepass.slang's: the normal is in z and w.
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion;

[[vk::binding(21, 0)]]
RaytracingAccelerationStructure ray_scene;

static const float k_two_pi = 6.2831853;

// Whether nothing is in the way.
bool reaches(float3 from, float3 way, float far) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = 0.0;
    ray.TMax = far;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(ray_scene, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed();
    return query.CommittedStatus() == COMMITTED_NOTHING;
}

// Two directions across another: Duff and others'.
void axes_across(float3 way, out float3 right, out float3 up) {
    const float side = way.z >= 0.0 ? 1.0 : -1.0;
    const float a = -1.0 / (side + way.z);
    const float b = way.x * way.y * a;
    right = float3(1.0 + side * way.x * way.x * a, side * b, -side * way.x);
    up = float3(b, side + way.y * way.y * a, -way.y);
}

// How much of a light is seen from a point: a disk `radius` across from its middle, `toward` away.
// `skipped` is how much of the way, next to the light, is left out.
float seen(float3 from, float3 toward, float radius, float skipped, float2 noise) {
    float3 right;
    float3 up;
    axes_across(normalize(toward), right, up);
    const int count = max(int(screen.rays.z + 0.5), 1);
    float sum = 0.0;
    for (int index = 0; index < count; ++index) {
        // Evenly over the disk, each a golden angle on from the last.
        const float away = radius * sqrt((float(index) + noise.y) / float(count));
        const float angle = noise.x * k_two_pi + float(index) * 2.3999632;
        const float3 way = toward + (right * cos(angle) + up * sin(angle)) * away;
        const float far = length(way);
        sum += reaches(from, way / far, max(far - skipped, 0.0)) ? 1.0 : 0.0;
    }
    return sum / float(count);
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    const float3 world = world_at(uv_of(texel), depth);
    const float3 normal = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    // Off the surface by more than depth's own steps.
    const float3 from = world + normal * (0.002 + distance_of(depth) * 0.001);
    const uint parts = uint(screen.rays.w + 0.5);

    // Interleaved gradient noise, moved each frame when temporal anti-aliasing averages frames.
    const float2 pixel = float2(texel) + 5.588238 * screen.occlusion.z;
    const float noise = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    const float second = frac(52.9829189 * frac(dot(pixel.yx + 47.0, float2(0.06711056, 0.00583715))));

    float3 light = float3(1.0, 1.0, 1.0);
    if ((parts & 1) != 0) {
        const float3 to_sun = frame.direction_to_light.xyz;
        light.x = dot(normal, to_sun) > 0.0
                      ? seen(from, to_sun * 10000.0, screen.rays.x * 10000.0, 0.0,
                             float2(noise, second))
                      : 0.0;
    }
    for (int lamp = 0; lamp < 2; ++lamp) {
        const float4 position_range = screen.ray_lamps[lamp * 3];
        const float4 direction_outer = screen.ray_lamps[lamp * 3 + 1];
        const float3 toward = position_range.xyz - from;
        const float distance = length(toward);
        // What the lamp doesn't reach stays as it is, as nothing reads it.
        if (distance >= position_range.w || distance < 1e-4) {
            continue;
        }
        const bool spot = direction_outer.w > -1.5;
        if (spot && dot(-toward, direction_outer.xyz) < direction_outer.w * distance) {
            continue;
        }
        float reached = 0.0;
        if (dot(normal, toward) > 0.0) {
            // What is as near the lamp as its bulb casts no shadow, as in the shadow maps.
            const float skipped = max(clamp(position_range.w * 0.005, 0.02, 0.1), screen.rays.y);
            const float turned = frac(noise + 0.5 * float(lamp + 1) * 0.618034);
            reached = seen(from, toward, screen.rays.y, skipped, float2(turned, second));
        }
        if (lamp == 0) {
            light.y = reached;
        } else {
            light.z = reached;
        }
    }
    return float4(1.0, light);
}
