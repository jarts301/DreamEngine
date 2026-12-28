// Eats a model away, with a glowing edge. Each entity has its own four numbers, so many can each be
// at their own point, and look their own way, and still be drawn together:
//   entity_values.x       how much is gone, from 0 to 1
//   entity_values.y       makes the holes fall elsewhere
//   more_entity_values.x  how many holes fit across one of the model's units
//   more_entity_values.y  how wide the glowing edge is
struct Parameters {
    [Default(3.0, 1.1, 0.25)] float3 edge_color;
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
    static override void surface(MaterialPixel p, inout Surface s) {
        const float gone = p.entity_values.x;
        if (gone <= 0.0) {
            return;
        }
        // Above 0 where something is left.
        // The holes stay where they are on the model as it moves.
        const float left =
            noise((p.model_position + p.entity_values.y * 7.3) * p.more_entity_values.x) - gone;
        // The material is cut out, so pixels with an alpha under its cutoff aren't drawn, and cast
        // no shadow.
        s.base_color.a = left > 0.0 ? 1.0 : 0.0;
        const float edge = 1.0 - saturate(left / max(p.more_entity_values.y, 0.001));
        s.emissive += parameters().edge_color * edge;
    }
};
