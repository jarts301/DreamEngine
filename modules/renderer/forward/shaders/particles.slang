// Particles (ADR 0038): one square per instance, turned to face the camera, textured or drawn as a
// soft round dot, unlit, and with soft particles fading where they meet the scene (ADR 0058).
// Output is linear and premultiplied by alpha, for the premultiplied blend: an alpha particle
// covers what is behind it by its opacity, and an additive one writes an alpha of 0, so it only
// adds its light.

// The start of the renderer's frame block; see forward.slang.
struct FrameUniforms {
    float4x4 view_projection;
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);

[[vk::binding(1, 0)]]
Sampler2D particle_texture;

// The scene's depth, for soft particles (ADR 0058): texture slot 1, read at texel centers.
[[vk::binding(2, 0)]]
Sampler2D scene_depth : register(t1) : register(s1);

struct ParticleConstants {
    // The camera's right and up directions in world space, unit length, and in w, for soft
    // particles, one over the scene depth's width and height.
    float4 right;
    float4 up;
    // x: 1 to read the texture, 0 to draw a soft dot. y: for soft particles, how far before the
    // scene's surfaces they fade out, in meters, or 0; z and w: the camera's near and far distances.
    float4 settings;
    // For particles moved on the GPU (ADR 0066), whose instances don't say: x, 1 if additive; y,
    // the slot of the first instance drawn, and z, the buffer's slots, after the last of which
    // they wrap to the first (ADR 0079).
    float4 batch;
};

#if DREAM_GPU_PARTICLES
// Particles moved on the GPU (ADR 0066): each instance, as particles_simulate_compute.slang
// writes it, is four float4 in this storage buffer, in the order of VertexInput's.
[[vk::binding(10, 0)]]
StructuredBuffer<float4> gpu_instances : register(t8);
#endif

[[vk::push_constant]]
ConstantBuffer<ParticleConstants> constants : register(b1);

struct VertexInput {
    // A corner of the square, from -0.5 to 0.5.
    [[vk::location(0)]] float2 corner : POSITION;
#if DREAM_GPU_PARTICLES
#if DREAM_SPIRV
    // The instance's index. In SPIR-V, SV_InstanceID would subtract the draw's first instance,
    // which needs a Vulkan feature the engine doesn't turn on and which OpenGL ES can't read; the
    // engine's draws always start at instance 0, so this is the same.
    uint instance : SV_VulkanInstanceID;
#else
    uint instance : SV_InstanceID;
#endif
#else
    // Per instance: the middle in world space and the size across, the linear color with opacity,
    // in x and y the cosine and sine of its rotation, in z 1 if additive, and the part of the
    // texture it shows, left, top, right and bottom, such as a flipbook's frame (ADR 0055).
    [[vk::location(1)]] float4 position_size : TEXCOORD1;
    [[vk::location(2)]] float4 color : TEXCOORD2;
    [[vk::location(3)]] float4 turn : TEXCOORD3;
    [[vk::location(4)]] float4 uv_rect : TEXCOORD4;
#endif
};

struct VertexOutput {
    float4 position : SV_Position;
    // Across the square, from 0 to 1, for the soft dot, and in the texture, for its frame.
    float2 uv : TEXCOORD0;
    float2 texture_uv : TEXCOORD2;
    float4 color : COLOR;
    float additive : TEXCOORD1;
};

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
#if DREAM_GPU_PARTICLES
    const uint slot = (uint(constants.batch.y) + input.instance) % uint(constants.batch.z);
    const float4 position_size = gpu_instances[slot * 4];
    const float4 color = gpu_instances[slot * 4 + 1];
    const float4 turn = gpu_instances[slot * 4 + 2];
    const float4 uv_rect = gpu_instances[slot * 4 + 3];
    const float additive = constants.batch.x;
#else
    const float4 position_size = input.position_size;
    const float4 color = input.color;
    const float4 turn = input.turn;
    const float4 uv_rect = input.uv_rect;
    const float additive = turn.z;
#endif
    const float2 turned = float2(input.corner.x * turn.x - input.corner.y * turn.y,
                                 input.corner.x * turn.y + input.corner.y * turn.x);
    const float3 world =
        position_size.xyz +
        (constants.right.xyz * turned.x + constants.up.xyz * turned.y) * position_size.w;
    VertexOutput output;
    output.position = mul(frame.view_projection, float4(world, 1.0));
    output.uv = float2(input.corner.x + 0.5, 0.5 - input.corner.y);
    output.texture_uv = lerp(uv_rect.xy, uv_rect.zw, output.uv);
    output.color = color;
    output.additive = additive;
    return output;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    float4 shade;
    if (constants.settings.x > 0.5) {
        shade = particle_texture.Sample(input.texture_uv);
    } else {
        // Brightest in the middle, fading smoothly to nothing at the edge.
        const float edge = saturate(1.0 - length(input.uv * 2.0 - 1.0));
        shade = float4(1.0, 1.0, 1.0, edge * edge * (3.0 - 2.0 * edge));
    }
    float4 color = input.color * shade;
    if (constants.settings.y > 0.0) {
        // How far behind the particle the scene's surface is, along the view: both depths, from 0
        // at the near plane to 1 at the far one, as distances. It fades out over the last stretch,
        // and is gone behind the surface, as the depth test it doesn't have would do.
        const float near = constants.settings.z;
        const float far = constants.settings.w;
        // At the middle of this pixel's texel, which every backend reads exactly.
        const float2 texel =
            (floor(input.position.xy) + 0.5) * float2(constants.right.w, constants.up.w);
        const float scene = scene_depth.SampleLevel(texel, 0.0).r;
        const float scene_distance = near * far / (far - scene * (far - near));
        const float own_distance = near * far / (far - input.position.z * (far - near));
        color.a *= saturate((scene_distance - own_distance) / constants.settings.y);
    }
    const float alpha = saturate(color.a);
    return float4(color.rgb * alpha, input.additive > 0.5 ? 0.0 : alpha);
}
