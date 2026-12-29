// What the FSR passes share. Not a shader of its own.

struct FsrConstants {
    // xy: the size of the picture read, in texels. z: how much to sharpen, from 0 to 1.
    float4 picture;
};

[[vk::push_constant]]
ConstantBuffer<FsrConstants> constants : register(b1);

// Read texel by texel. Texture slot 1.
[[vk::binding(2, 0)]]
Texture2D<float4> picture : register(t1);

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

float3 texel(int2 at) {
    const int2 inside = clamp(at, int2(0, 0), int2(constants.picture.xy) - 1);
    return picture.Load(int3(inside, 0)).rgb;
}

// Twice the brightness, near enough.
float brightness(float3 color) {
    return color.b * 0.5 + (color.r * 0.5 + color.g);
}
