// Copies a picture that a spot light shines through into its place in the texture that lit surfaces
// and the fog read them all from, for the 'forward_hd' renderer (ADR 0165).

// sRGB colors, read as linear light. Texture slot 0.
[[vk::binding(1, 0)]]
Sampler2D picture : register(t0) : register(s0);

struct VertexInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

struct PatternConstants {
    // The picture's place, from the texture's top left: its corner and its size, as shares of the
    // texture's.
    float4 place;
};

[[vk::push_constant]]
ConstantBuffer<PatternConstants> constants : register(b1);

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    const float2 at = constants.place.xy + input.uv * constants.place.zw;
    VertexOutput output;
    output.position = float4(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, 0.5, 1.0);
    output.uv = input.uv;
    return output;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float4 color = picture.Sample(input.uv);
    // Where the picture is see-through, no light passes, as through a painted slide's black.
    return float4(color.rgb * color.a, 1.0);
}
