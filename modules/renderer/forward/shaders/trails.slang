// Trails (ADR 0057): ribbons facing the camera, made on the CPU each frame as triangles, textured
// or brightest along their middle, unlit. As particles.slang, output is linear and premultiplied by
// alpha: an alpha trail covers what is behind it by its opacity, and an additive one writes an
// alpha of 0, so it only adds its light.

// The start of the renderer's frame block; see forward.slang.
struct FrameUniforms {
    float4x4 view_projection;
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);

[[vk::binding(1, 0)]]
Sampler2D trail_texture;

struct TrailConstants {
    // x: 1 to read the texture, 0 to fade to the edges; y: 1 if additive.
    float4 settings;
};

[[vk::push_constant]]
ConstantBuffer<TrailConstants> constants : register(b1);

struct VertexInput {
    // In world space, already moved to the ribbon's edge.
    [[vk::location(0)]] float3 position : POSITION;
    // Along the trail from its tail, 0, to its head, 1, and across it, from one edge, 0, to the
    // other, 1.
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    // Linear, with its opacity.
    [[vk::location(2)]] float4 color : COLOR;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR;
};

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    VertexOutput output;
    output.position = mul(frame.view_projection, float4(input.position, 1.0));
    output.uv = input.uv;
    output.color = input.color;
    return output;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    float4 shade;
    if (constants.settings.x > 0.5) {
        shade = trail_texture.Sample(input.uv);
    } else {
        // Brightest along the middle, fading smoothly to nothing at both edges.
        const float edge = saturate(1.0 - abs(input.uv.y * 2.0 - 1.0));
        shade = float4(1.0, 1.0, 1.0, edge * edge * (3.0 - 2.0 * edge));
    }
    const float4 color = input.color * shade;
    const float alpha = saturate(color.a);
    return float4(color.rgb * alpha, constants.settings.y > 0.5 ? 0.0 : alpha);
}
