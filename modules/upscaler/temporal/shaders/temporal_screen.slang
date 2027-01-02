// What the passes that enlarge while adding up frames share (ADR 0203). Not a shader of its own.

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

// Colors are averaged as a tone curve would show them, so one very bright sample doesn't outweigh
// the rest, and flicker.
float3 dimmed(float3 color) {
    return color / (1.0 + max(color.r, max(color.g, color.b)));
}

float3 undimmed(float3 color) {
    return color / max(1.0 - max(color.r, max(color.g, color.b)), 1.0 / 60000.0);
}

// Brightness and two of color, in which the colors around a pixel fill a tighter box.
float3 to_ycocg(float3 c) {
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b,
                  -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 from_ycocg(float3 c) {
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}
