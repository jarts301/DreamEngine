// Light around the silhouette, to set a character off from what is behind it.
struct Parameters {
    [Default(0.35, 0.7, 1.4)] float3 color;
    // Higher is thinner.
    [Default(3.0)] float power;
};
#include "dream/material.slang"

struct Material : IMaterial {
    static override void finish(MaterialPixel p, Surface s, inout float3 color) {
        const float facing = saturate(dot(normalize(s.normal), p.to_camera));
        color += parameters().color * pow(1.0 - facing, parameters().power);
    }
};
