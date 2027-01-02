// Moves a character's vertices by its joints, as skinning.slang does while it is drawn, into a buffer
// that the ray scene is built from (ADR 0202). Without joints it copies them, for a face whose shape
// changes. Only for what traces rays, as the name's ending says.

struct Uniforms {
    // x: how many vertices. y: how many joints, 0 to copy.
    uint4 counts;
    // Three rows of a 3x4 matrix for each joint.
    float4 joints[768];
};

[[vk::binding(8, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b2);

// renderer::MeshVertex, 14 numbers each, of which the last two are bytes.
[[vk::binding(10, 0)]]
StructuredBuffer<float> vertices : register(t8);
// The same without those two, in three elements.
[[vk::binding(11, 0)]]
RWStructuredBuffer<float4> moved : register(u1);

[shader("compute")]
[numthreads(64, 1, 1)]
void compute_main(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= uniforms.counts.x) {
        return;
    }
    const uint at = thread.x * 14;
    float3 position = float3(vertices[at], vertices[at + 1], vertices[at + 2]);
    float3 normal = float3(vertices[at + 3], vertices[at + 4], vertices[at + 5]);
    const float2 uv = float2(vertices[at + 6], vertices[at + 7]);
    float4 tangent =
        float4(vertices[at + 8], vertices[at + 9], vertices[at + 10], vertices[at + 11]);
    if (uniforms.counts.y > 0) {
        const uint joints = asuint(vertices[at + 12]);
        const uint weights = asuint(vertices[at + 13]);
        float4 rows[3] = {float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0),
                          float4(0.0, 0.0, 0.0, 0.0)};
        for (uint index = 0; index < 4; ++index) {
            const uint joint = min((joints >> (index * 8)) & 255, uniforms.counts.y - 1) * 3;
            const float weight = float((weights >> (index * 8)) & 255) / 255.0;
            for (uint row = 0; row < 3; ++row) {
                rows[row] += uniforms.joints[joint + row] * weight;
            }
        }
        const float4 p = float4(position, 1.0);
        position = float3(dot(rows[0], p), dot(rows[1], p), dot(rows[2], p));
        normal = float3(dot(rows[0].xyz, normal), dot(rows[1].xyz, normal), dot(rows[2].xyz, normal));
        tangent.xyz = float3(dot(rows[0].xyz, tangent.xyz), dot(rows[1].xyz, tangent.xyz),
                             dot(rows[2].xyz, tangent.xyz));
    }
    moved[thread.x * 3] = float4(position, normal.x);
    moved[thread.x * 3 + 1] = float4(normal.yz, uv);
    moved[thread.x * 3 + 2] = tangent;
}
