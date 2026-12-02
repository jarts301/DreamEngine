// Clears part of the shadow map to the far plane, where the scissor allows, so a square can be drawn
// again while the rest of the map keeps what it had (ADR 0061). The pipeline writes depth whatever
// is there and has no fragment shader.

struct VertexInput {
    [[vk::location(0)]] float2 position : POSITION;
};

[shader("vertex")]
float4 vertex_main(VertexInput input) : SV_Position {
    return float4(input.position, 1.0, 1.0);
}

// Never used: the pipeline has no fragment shader. Every shader file has both stages.
[shader("fragment")]
float4 fragment_main() : SV_Target {
    return float4(0.0, 0.0, 0.0, 1.0);
}
