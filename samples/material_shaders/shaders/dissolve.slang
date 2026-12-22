// Eats a model away, with a glowing edge. entity_values.x is how much is gone, from 0 to 1, and
// entity_values.y makes the holes fall elsewhere, so many entities can each be at their own point
// and still be drawn together.
struct Parameters {
    [Default(3.0, 1.1, 0.25)] float3 edge_color;
    [Default(0.07)] float edge_width;
    // How many holes fit across one of the model's units.
    [Default(1.8)] float grain;
};
#include "dream/material.slang"

float hash(float3 p) {
    p = frac(p * 0.3183099 + 0.1);
    p *= 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

// Smooth noise from 0 to 1.
float noise(float3 p) {
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * (3.0 - 2.0 * f);
    const float near = lerp(lerp(hash(i), hash(i + float3(1, 0, 0)), u.x),
                            lerp(hash(i + float3(0, 1, 0)), hash(i + float3(1, 1, 0)), u.x), u.y);
    const float far =
        lerp(lerp(hash(i + float3(0, 0, 1)), hash(i + float3(1, 0, 1)), u.x),
             lerp(hash(i + float3(0, 1, 1)), hash(i + float3(1, 1, 1)), u.x), u.y);
    return lerp(near, far, u.z);
}

struct Material : IMaterial {
    static override void move_vertex(inout MaterialVertex v) {
        // The holes stay where they are on the model as it moves: this model has no vertex colors,
        // so its place in the model rides to `surface` in them.
        v.color.rgb = v.position;
    }

    static override void surface(MaterialPixel p, inout Surface s) {
        const float gone = p.entity_values.x;
        if (gone <= 0.0) {
            return;
        }
        // Above 0 where something is left.
        const float left = noise((p.color.rgb + p.entity_values.y * 7.3) * parameters().grain) - gone;
        // The material is cut out, so pixels with an alpha under its cutoff aren't drawn, and cast
        // no shadow.
        s.base_color.a = left > 0.0 ? 1.0 : 0.0;
        const float edge = 1.0 - saturate(left / max(parameters().edge_width, 0.001));
        s.emissive += parameters().edge_color * edge;
    }
};
