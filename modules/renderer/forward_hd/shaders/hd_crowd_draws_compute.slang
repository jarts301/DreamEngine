// Writes the draws of a frame's crowds, of nothing yet, for hd_crowd_compute.slang to count copies
// into (ADR 0191). One thread for each.

struct Uniforms {
    // Up to 31 draws. x: which. y: how many indices it draws. z: its first index.
    uint4 draws[31];
    // x: how many draws.
    uint4 count;
};

[[vk::binding(0, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b0);

// Two elements a draw, as rhi::DrawIndexedArguments.
[[vk::binding(11, 0)]]
RWStructuredBuffer<uint4> draws : register(u1);

[shader("compute")]
[numthreads(31, 1, 1)]
void compute_main(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= uniforms.count.x) {
        return;
    }
    const uint4 draw = uniforms.draws[thread.x];
    draws[draw.x * 2] = uint4(draw.y, 0, draw.z, 0);
    draws[draw.x * 2 + 1] = uint4(0, 0, 0, 0);
}
