// The benchmark's work (ADR 0105): a pixel lit by a few lights on a bumpy, rough surface, as the
// renderer's pixels are, with a texture read for each. Changing it changes every score, so
// shading_benchmark.cpp's k_workload must change with it.

[[vk::binding(1, 0)]]
Sampler2D surface : register(t0) : register(s0);

struct VertexInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    VertexOutput output;
    output.position = float4(input.position, 0.5, 1.0);
    output.uv = input.uv;
    return output;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float2 at = input.uv * 2.0 - 1.0;
    const float3 eye = normalize(float3(-at, 2.0));
    float3 total = float3(0.0, 0.0, 0.0);
    for (int light = 0; light < 8; ++light) {
        const float turn = float(light);
        const float3 texel = surface.Sample(input.uv * (4.0 + turn)).rgb;
        const float3 normal = normalize(float3(texel.xy - 0.5, 1.0));
        const float roughness = 0.2 + 0.6 * texel.z;
        const float3 to_light = float3(cos(turn) - at.x, sin(turn) - at.y, 1.0);
        const float distance_squared = dot(to_light, to_light);
        const float3 direction = to_light * rsqrt(distance_squared);
        const float3 halfway = normalize(direction + eye);
        // GGX's distribution and visibility, and Schlick's Fresnel.
        const float facing = saturate(dot(normal, direction));
        const float a2 = roughness * roughness * roughness * roughness;
        const float n_h = saturate(dot(normal, halfway));
        const float d = n_h * n_h * (a2 - 1.0) + 1.0;
        const float n_v = saturate(dot(normal, eye));
        const float visibility =
            0.5 / max(facing * sqrt(n_v * n_v * (1.0 - a2) + a2) +
                          n_v * sqrt(facing * facing * (1.0 - a2) + a2), 1e-4);
        const float fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(direction, halfway)), 5.0);
        total += (texel * 0.3 + a2 / (3.14159 * d * d) * visibility * fresnel) * facing /
                 distance_squared;
    }
    // Faint, so that layers drawn over each other all count: none covers the ones before.
    return float4(saturate(total) * 0.05, 0.05);
}
