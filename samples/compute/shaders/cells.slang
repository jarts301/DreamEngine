// Draws the compute sample's grid of cells over the window (ADR 0064), each cell the color the
// compute shader wrote for it into the storage buffer, read here by any shader stage that needs it.
// A thin dark line between cells shows where each begins.

struct Uniforms {
    // x and y: the grid's columns and rows. z: the time in seconds. w: unused.
    float4 grid;
};

[[vk::binding(0, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b0);

[[vk::binding(10, 0)]]
StructuredBuffer<float4> cells : register(t8);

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
    output.position = float4(input.position, 0.0, 1.0);
    output.uv = input.uv;
    return output;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float2 grid = uniforms.grid.xy;
    const float2 at = saturate(input.uv) * grid;
    const uint2 cell = min(uint2(at), uint2(grid) - 1);
    const float4 color = cells[cell.y * uint(grid.x) + cell.x];
    const float2 inside = frac(at);
    const float edge = min(min(inside.x, inside.y), min(1.0 - inside.x, 1.0 - inside.y));
    return float4(color.rgb * (edge < 0.04 ? 0.25 : 1.0), 1.0);
}
