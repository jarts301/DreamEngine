// Skinning for the forward renderer's shaders (ADR 0036, 0071), included by the ones compiled with
// DREAM_SKINNED defined; it isn't a shader of its own.
//
// Every skinned part's joints are written once a frame into the lights' texture, after the
// lights' rows, each joint's skinning matrix as three texels, the rows of a 3x4 matrix, from the
// part's vertices to the model's space as the skeleton is posed. Each instance's first model
// column carries, in its w, the texel its part's first joint starts at; the column's w is
// otherwise 0. A vertex names up to four joints, as bytes read from 0 to 1, with weights that add
// up to 1.

#if !defined(DREAM_LIGHT_DATA)
#define DREAM_LIGHT_DATA 1
// Texture slot 1: binding 2 / register t1, read texel by texel, so without a sampler.
[[vk::binding(2, 0)]]
Texture2D<float4> light_data : register(t1);
static const int k_light_texture_width = 256;
#endif

// One texel of the joints, counted from the texture's start; unsigned, as dividing is cheaper.
float4 joint_texel(uint texel) {
    const uint width = uint(k_light_texture_width);
    return light_data.Load(int3(int(texel % width), int(texel / width), 0));
}

// Moves a position, a normal and a tangent by the vertex's joints, those of the part whose first
// joint starts at texel `first`.
void skin(float first, float4 joints, float4 weights, inout float3 position, inout float3 normal,
          inout float3 tangent) {
    const uint base = uint(first + 0.5);
    float4 row_x = float4(0.0, 0.0, 0.0, 0.0);
    float4 row_y = float4(0.0, 0.0, 0.0, 0.0);
    float4 row_z = float4(0.0, 0.0, 0.0, 0.0);
    for (int index = 0; index < 4; ++index) {
        const uint joint = base + uint(joints[index] * 255.0 + 0.5) * 3u;
        const float weight = weights[index];
        row_x += joint_texel(joint) * weight;
        row_y += joint_texel(joint + 1u) * weight;
        row_z += joint_texel(joint + 2u) * weight;
    }
    const float4 p = float4(position, 1.0);
    position = float3(dot(row_x, p), dot(row_y, p), dot(row_z, p));
    normal = float3(dot(row_x.xyz, normal), dot(row_y.xyz, normal), dot(row_z.xyz, normal));
    tangent = float3(dot(row_x.xyz, tangent), dot(row_y.xyz, tangent), dot(row_z.xyz, tangent));
}

// The same, for a position alone, as the shadow passes need.
float3 skin_position(float first, float4 joints, float4 weights, float3 position) {
    float3 normal = float3(0.0, 0.0, 1.0);
    float3 tangent = float3(1.0, 0.0, 0.0);
    skin(first, joints, weights, position, normal, tangent);
    return position;
}
