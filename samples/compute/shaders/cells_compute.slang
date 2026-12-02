// Fills the compute sample's grid of cells with colors (ADR 0064): one thread a cell, writing a
// storage buffer that cells.slang then draws. Each cell's color drifts with time and with where it
// is, so a wrong index or a missing write shows as a broken pattern.

struct Uniforms {
    // x and y: the grid's columns and rows. z: the time in seconds. w: unused.
    float4 grid;
};

[[vk::binding(0, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b0);

[[vk::binding(10, 0)]]
RWStructuredBuffer<float4> cells : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void compute_main(uint3 thread : SV_DispatchThreadID) {
    const uint columns = uint(uniforms.grid.x);
    const uint rows = uint(uniforms.grid.y);
    if (thread.x >= columns * rows) {
        return;
    }
    const float2 cell = float2(float(thread.x % columns), float(thread.x / columns));
    const float2 at = cell / float2(float(columns - 1), float(rows - 1));
    const float time = uniforms.grid.z;
    // Three waves crossing the grid, one for each channel.
    const float3 color = 0.5 + 0.5 * cos(6.2831853 * (float3(at.x, at.y, at.x + at.y) * 0.8 +
                                                      float3(0.0, 0.33, 0.67) + time * 0.1));
    cells[thread.x] = float4(color, 1.0);
}
