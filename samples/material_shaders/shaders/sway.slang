// Sways in the wind: leaves, grass, flags. The higher a vertex is, the further it goes.
struct Parameters {
    // How far the top of the model moves, in its own units.
    [Default(0.15)] float strength;
    [Default(1.6)] float speed;
    // Where the wind blows, in the model's space.
    [Default(1.0, 0.0, 0.4)] float3 wind;
    // Multiplies the color where the leaves have bent the most.
    [Default(1.25, 1.2, 0.8)] float3 bent_color;
};
#include "dream/material.slang"

struct Material : IMaterial {
    // From -1 to 1, different for each tree by where it stands.
    static float gust(float3 origin) {
        const float phase = origin.x * 0.7 + origin.z * 0.9;
        const float t = time() * parameters().speed + phase;
        return sin(t) * 0.7 + sin(t * 2.3 + 1.0) * 0.3;
    }

    static override void move_vertex(inout MaterialVertex v) {
        // The vertex color says how much each vertex gives, where the model has one: painted in
        // Blender, black at a branch and white at a leaf's tip.
        const float give = saturate(v.position.y * 0.5 + 0.5) * v.color.r;
        const float flutter = sin(time() * 7.0 + v.position.x * 9.0 + v.position.z * 7.0) * 0.15;
        const float move = (gust(v.origin) + flutter) * give;
        v.position += parameters().wind * move * parameters().strength;
        // For `surface`, which has no use for the texture coordinates of a model without textures.
        v.color.g = abs(move);
    }

    static override void surface(MaterialPixel p, inout Surface s) {
        s.base_color.rgb *= lerp(float3(1.0), parameters().bent_color, saturate(p.color.g));
    }
};
