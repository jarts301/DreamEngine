// Bends in the scene's wind: leaves, grass, flags. The higher a vertex is, the further it goes.
struct Parameters {
    // How far the top of the model moves in a wind of strength 1, in its own units.
    [Default(0.15)] float strength;
    // Multiplies the color where the leaves have bent the most.
    [Default(1.25, 1.2, 0.8)] float3 bent_color;
};
#include "dream/material.slang"

struct Material : IMaterial {
    static override void move_vertex(inout MaterialVertex v) {
        // The vertex color says how much each vertex gives, where the model has one: painted in
        // Blender, black at a branch and white at a leaf's tip.
        const float give = saturate(v.position.y * 0.5 + 0.5) * v.color.r;
        const float3 push = wind_on(v);
        const float flutter = sin(time() * 7.0 + v.position.x * 9.0 + v.position.z * 7.0) * 0.15;
        v.position += push * (1.0 + flutter) * give * parameters().strength;
        // For `surface`, which has no use for the texture coordinates of a model without textures.
        v.color.g = length(push) * give;
    }

    static override void surface(MaterialPixel p, inout Surface s) {
        s.base_color.rgb *= lerp(float3(1.0), parameters().bent_color, saturate(p.color.g));
    }
};
