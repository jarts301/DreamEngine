// What the two passes that fill the fog's boxes share (ADR 0164). Not a shader of its own.

// forward.slang's block, with the scene's fog in light_view_projection.
struct FrameUniforms {
    float4x4 view_projection;
    float4 camera_position;
    float4 direction_to_light;
    float4 light_color_and_ambient;
    float4x4 light_view_projection;
    float4 cascade_columns[16];
    float4 cascade_far;
    float4 cascade_normal_offset;
    float4 shadow_settings;
    float4 camera_forward;
    float4 environment;
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);

struct FogUniforms {
    // From clip space to the world, and from the world to the last frame's clip space, as columns.
    float4 clip_to_world[4];
    float4 world_to_last[4];
    // xyz: the camera's forward direction. w: how far along it the boxes reach, in meters.
    float4 forward;
    // xyz: where in each box its light is worked out this frame, from -0.5 to 0.5 of the box from
    // its middle. w: how much of the last frame's to keep.
    float4 place;
    // x: how much of the light that shines on the fog it sends on. y: how much more of it goes
    // straight on than back, from -1 to 1. z: 1 when there are point and spot lights.
    float4 scattering;
    // How the fog gathers in patches (ADR 0186). xyz: how far they have drifted. w: 1 over their
    // size.
    float4 drift;
    // x: how much it does, from 0 to 1. y: how many places have fog of their own.
    float4 gathers;
    // Six for each of those: the rows of the matrix from the world to its box, from -0.5 to 0.5; its
    // color and density; how much of it is edge, whether it is round, and how much it gathers in
    // patches; and their drift.
    float4 patches[192];
};

[[vk::binding(8, 0)]]
ConstantBuffer<FogUniforms> fog : register(b2);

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

// Which box a pixel of the flat texture is: across, down and deep, from 0.
float3 box_at(float2 uv) {
    const float2 texel = floor(uv * k_fog_boxes * float(k_fog_slices_across));
    const float2 corner = floor(texel / k_fog_boxes);
    return float3(texel - corner * k_fog_boxes, corner.y * float(k_fog_slices_across) + corner.x);
}

// From the camera through a place on screen, one meter along the view.
float3 ray_through(float2 uv) {
    const float4 far = fog.clip_to_world[0] * (uv.x * 2.0 - 1.0) +
                       fog.clip_to_world[1] * (1.0 - uv.y * 2.0) + fog.clip_to_world[2] +
                       fog.clip_to_world[3];
    const float3 toward = far.xyz / far.w - frame.camera_position.xyz;
    return toward / max(dot(toward, fog.forward.xyz), 1e-5);
}
