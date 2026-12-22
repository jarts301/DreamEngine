// A pool: a flat model whose normals ripple, clearer from above than from the side.
struct Parameters {
    [Default(0.02, 0.12, 0.16)] float3 deep_color;
    [Default(0.12)] float height;
    // How many waves fit across a meter, about.
    [Default(0.9)] float scale;
    [Default(1.1)] float speed;
};
#include "dream/material.slang"

struct Material : IMaterial {
    // How steep the water is along X and Z: the slopes of a few waves that cross.
    static float2 slope(float2 at) {
        const float2 directions[4] = { float2(0.8, 0.6), float2(-0.5, 0.87), float2(0.96, -0.28),
                                       float2(-0.2, -0.98) };
        float2 sum = float2(0.0, 0.0);
        float frequency = 6.2832 * parameters().scale;
        float height = parameters().height;
        for (int i = 0; i < 4; ++i) {
            const float t = dot(directions[i], at) * frequency +
                            time() * parameters().speed * (1.0 + 0.6 * float(i));
            sum += directions[i] * cos(t) * height;
            frequency *= 1.7;
            height *= 0.75;
        }
        return sum;
    }

    static override void surface(MaterialPixel p, inout Surface s) {
        const float2 slopes = slope(p.position.xz);
        s.normal = normalize(float3(-slopes.x, 1.0, -slopes.y));
        const float facing = saturate(dot(s.normal, p.to_camera));
        s.base_color = float4(parameters().deep_color, lerp(0.95, 0.55, facing));
        s.metallic = 0.0;
        s.roughness = 0.08;
    }
};
