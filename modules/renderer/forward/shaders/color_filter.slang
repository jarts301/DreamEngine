// The finished frame, scene and interface, onto the window through a color matrix, such as the
// filters for color-blind players (ADR 0103). The frame is texture slot 1, as in tonemap.slang, read
// as linear colors, and the window's sRGB format encodes the result.

struct ColorFilterConstants {
    // The matrix's rows: red, green and blue out, each from the red, green and blue in.
    float4 red;
    float4 green;
    float4 blue;
};

[[vk::push_constant]]
ConstantBuffer<ColorFilterConstants> constants : register(b1);

[[vk::binding(2, 0)]]
Sampler2D frame : register(t1) : register(s1);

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
    const float3 color = frame.Sample(input.uv).rgb;
    const float3 filtered = float3(dot(constants.red.rgb, color), dot(constants.green.rgb, color),
                                   dot(constants.blue.rgb, color));
    return float4(saturate(filtered), 1.0);
}
