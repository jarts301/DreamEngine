// What the 'forward_hd' renderer's passes over the whole screen share (ADR 0163). Not a shader of
// its own.

struct ScreenUniforms {
    // From clip space to the world: the inverse of the camera's view-projection, as the scene was
    // drawn with it, as columns.
    float4 clip_to_world[4];
    // From this frame's clip space to the last one's, neither with its jitter, as columns.
    float4 clip_to_last[4];
    // xyz: the camera's position. w: the near plane's distance.
    float4 eye;
    // xyz: the camera's forward direction. w: the far plane's distance.
    float4 forward;
    // xyz: to the right on screen. w: half the projection's scale across.
    float4 right;
    // xyz: up on screen. w: half the projection's scale up.
    float4 up;
    // xy: the scene's size in pixels. zw: that of the pass's own target.
    float4 size;
    // Ambient occlusion's. x: how far it reaches, in meters. y: how strong it is, as a power. z: the
    // frame's place in the noise's cycle.
    float4 occlusion;
    // Temporal anti-aliasing's. x: 1 when there is a last frame to add to.
    float4 temporal;
};

[[vk::binding(0, 0)]]
ConstantBuffer<ScreenUniforms> screen : register(b0);

// The scene's depth, read texel by texel. Texture slot 1.
[[vk::binding(2, 0)]]
Texture2D<float> scene_depth : register(t1);

#if !defined(DREAM_OWN_VERTICES)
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
#endif

// The normal that hd_prepass.slang folded into a square, on whichever side of its mark for decals.
float3 unfolded(float2 p) {
    p.x -= p.x > 2.0 ? 4.0 : 0.0;
    float3 n = float3(p, 1.0 - abs(p.x) - abs(p.y));
    const float under = saturate(-n.z);
    n.x += n.x >= 0.0 ? -under : under;
    n.y += n.y >= 0.0 ? -under : under;
    return normalize(n);
}


// The scene's texel at a place on screen.
int2 texel_at(float2 uv) {
    return clamp(int2(uv * screen.size.xy), int2(0, 0), int2(screen.size.xy) - 1);
}

float depth_at(int2 texel) {
    return scene_depth.Load(int3(texel, 0));
}

// How far along the camera's view a depth is, in meters.
float distance_of(float depth) {
    const float near = screen.eye.w;
    const float far = screen.forward.w;
    return near * far / (far - depth * (far - near));
}

// Where in the world a pixel is.
float3 world_at(float2 uv, float depth) {
    const float4 world = screen.clip_to_world[0] * (uv.x * 2.0 - 1.0) +
                         screen.clip_to_world[1] * (1.0 - uv.y * 2.0) +
                         screen.clip_to_world[2] * depth + screen.clip_to_world[3];
    return world.xyz / world.w;
}

// The middle of a texel, in texture coordinates.
float2 uv_of(int2 texel) {
    return (float2(texel) + 0.5) / screen.size.xy;
}
