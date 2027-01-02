// What smooth surfaces mirror, by rays (ADR 0202): one from each pixel, which a rougher surface
// turns more at random. Writes the light, and how far it came in w, or 0 there for a surface that is
// too rough, or that the ray scene doesn't have.

#define DREAM_SCREEN_PER_DRAW 1

#include "screen.slang"
#include "scene_uniforms.slang"
#include "ray_hits.slang"
#include "ray_light.slang"

[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);
// hd_ray_surface_rays.slang's. Texture slot 10.
[[vk::binding(16, 0)]]
Texture2D<float4> ray_surface : register(t14);

// The facet that mirrors, of those that are seen from `eye`, in the surface's own axes: Dupuy and
// Benyoub's way to choose among GGX's.
float3 chosen_facet(float3 eye, float alpha, float2 noise) {
    const float3 stretched = normalize(float3(eye.xy * alpha, eye.z));
    const float angle = k_two_pi * noise.x;
    // Kept off the very edge, whose rays go far astray.
    const float z = (1.0 - noise.y * 0.9) * (1.0 + stretched.z) - stretched.z;
    const float away = sqrt(saturate(1.0 - z * z));
    const float3 facet = float3(away * cos(angle), away * sin(angle), z) + stretched;
    return normalize(float3(facet.xy * alpha, max(facet.z, 1e-4)));
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    const float4 surface = ray_surface.Load(int3(texel, 0));
    if (depth >= 1.0 || surface.w < 0.5 || surface.z >= screen.bounces.z) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float3 world = world_at(uv_of(texel), depth);
    const float3 geometric = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    const float3 normal = unfolded(surface.xy);
    const float3 to_eye = normalize(screen.eye.xyz - world);
    const uint2 pixel = uint2(texel);
    float3 facet = normal;
    if (surface.z > 0.06) {
        float3 right;
        float3 up;
        axes_across(normal, right, up);
        const float3 eye = float3(dot(to_eye, right), dot(to_eye, up), max(dot(to_eye, normal), 1e-3));
        const float3 chosen =
            chosen_facet(normalize(eye), surface.z * surface.z, ray_noise(pixel, 11u));
        facet = normalize(right * chosen.x + up * chosen.y + normal * chosen.z);
    }
    float3 way = reflect(-to_eye, facet);
    // A normal map may turn it into the surface: it goes along it then.
    const float into = dot(way, geometric);
    if (into < 0.01) {
        way = normalize(way + geometric * (0.02 - into));
    }
    const float3 from = off_surface(world, geometric, distance_of(depth));
    const float spread = 1.0 / (screen.up.w * screen.size.y) + surface.z * surface.z * 0.2;
    const RayHit hit = first_hit(from, way, 1000.0, spread, false);
    float3 light = hit.any ? light_from(hit, way, 2, ray_noise(pixel, 12u), ray_noise(pixel, 13u))
                           : surroundings(way, surface.z * 0.5);
    light *= min(1.0, lerp(60.0, 12.0, saturate(surface.z * 4.0)) / max(brightness(light), 1e-4));
    return float4(light, max(hit.distance, 0.001));
}
