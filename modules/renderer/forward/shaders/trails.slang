// Trails (ADR 0057): ribbons facing the camera, made on the CPU each frame as triangles, textured
// or brightest along their middle, unlit. As particles.slang, output is linear and premultiplied by
// alpha: an alpha trail covers what is behind it by its opacity, and an additive one writes an
// alpha of 0, so it only adds its light.

// The start of the renderer's frame block; see forward.slang.
struct FrameUniforms {
    float4x4 view_projection;
#if defined(DREAM_FOG)
    float4 camera_position;
    float4 direction_to_light;
    float4 light_color_and_ambient;
    // The scene's fog, in the scene's passes: see fog.slang.
    float4x4 light_view_projection;
#endif
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);

#if defined(DREAM_FOG)
#include "fog.slang"
#endif

[[vk::binding(1, 0)]]
Sampler2D trail_texture;

struct TrailConstants {
    // x: 1 to read the texture, 0 to fade to the edges; y: 1 if additive. For particles moved on
    // the GPU, z: the slot of the first trail drawn, and w: the buffer's slots, after the last of
    // which they wrap to the first (ADR 0079).
    float4 settings;
#if defined(DREAM_GPU_TRAILS)
    // The camera's place, and in w, how many points each trail keeps.
    float4 eye_points;
#endif
};

[[vk::push_constant]]
ConstantBuffer<TrailConstants> constants : register(b1);

#if defined(DREAM_GPU_TRAILS)
// Trails of particles moved on the GPU (ADR 0066), as particles_simulate_compute.slang keeps them:
// the emitter's transform, a row an element, then for each particle, 3 + the points each trail
// keeps: how many points it has and the next one's place in the ring; its color; its place in the
// world and the trail's width there; and the ring of points, in the emitter's space if the
// particles move in it, as the transform says, and in the world's otherwise.
[[vk::binding(10, 0)]]
StructuredBuffer<float4> gpu_trails : register(t8);

struct VertexInput {
    // The point along the trail, from its oldest, and the edge, 0 or 1.
    [[vk::location(0)]] float2 corner : POSITION;
#if defined(DREAM_SPIRV)
    // As in particles.slang: the engine's draws always start at instance 0.
    uint instance : SV_VulkanInstanceID;
#else
    uint instance : SV_InstanceID;
#endif
};
#else
struct VertexInput {
    // In world space, already moved to the ribbon's edge.
    [[vk::location(0)]] float3 position : POSITION;
    // Along the trail from its tail, 0, to its head, 1, and across it, from one edge, 0, to the
    // other, 1.
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    // Linear, with its opacity.
    [[vk::location(2)]] float4 color : COLOR;
};
#endif

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR;
#if defined(DREAM_FOG)
    // The fog in front of it (ADR 0146), worked out for each edge.
    float4 fog : TEXCOORD1;
#endif
};

#if defined(DREAM_GPU_TRAILS)
// The trail's point `index`, from its oldest, 0, to its particle, `count`, in the world.
float3 trail_point(uint first, uint count, uint next, uint keeps, float4x4 transform, uint index) {
    if (index >= count) {
        return gpu_trails[first + 2].xyz;
    }
    // The oldest is where the next would go once the ring is full, and the first otherwise.
    const uint oldest = count == keeps ? next : 0;
    const float3 point = gpu_trails[first + 3 + (oldest + index) % keeps].xyz;
    return mul(transform, float4(point, 1.0)).xyz;
}

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    VertexOutput output;
    const uint keeps = uint(constants.eye_points.w + 0.5);
    const uint slot = (uint(constants.settings.z) + input.instance) % uint(constants.settings.w);
    const uint first = 4 + slot * (3 + keeps);
    const float4 header = gpu_trails[first];
    const uint count = uint(header.x + 0.5);
    if (count == 0) {
        // No trail yet, or no particle: outside the view, so nothing is drawn.
        output.position = float4(0.0, 0.0, 2.0, 1.0);
        output.uv = float2(0.0, 0.0);
        output.color = float4(0.0, 0.0, 0.0, 0.0);
#if defined(DREAM_FOG)
        output.fog = float4(0.0, 0.0, 0.0, 0.0);
#endif
        return output;
    }
    const float4x4 transform =
        float4x4(gpu_trails[0], gpu_trails[1], gpu_trails[2], gpu_trails[3]);
    const uint next = uint(header.y + 0.5);
    // Segments past the trail's points have no length, at the particle.
    const uint index = min(uint(input.corner.x + 0.5), count);
    const float3 point = trail_point(first, count, next, keeps, transform, index);
    const uint previous = index == 0 ? 0 : index - 1;
    const float3 before = trail_point(first, count, next, keeps, transform, previous);
    const float3 after = trail_point(first, count, next, keeps, transform, min(index + 1, count));
    // Across the way the trail goes and the way to the camera, so it faces the camera as it turns.
    float3 side = cross(after - before, constants.eye_points.xyz - point);
    const float side_length = length(side);
    side = side_length > 1e-6 ? side / side_length : float3(1.0, 0.0, 0.0);
    // Narrowing and fading from the particle to where it was oldest, as runtime::Particles makes
    // the CPU module's.
    const float4 head = gpu_trails[first + 2];
    const float along = float(index + 1) / float(count + 1);
    const float width = head.w * along;
    const float3 edge = point + side * (width * (input.corner.y > 0.5 ? -0.5 : 0.5));
    output.position = mul(frame.view_projection, float4(edge, 1.0));
    output.uv = float2(float(index) / float(count), input.corner.y);
    const float4 color = gpu_trails[first + 1];
    output.color = float4(color.rgb, color.a * along);
#if defined(DREAM_FOG)
    output.fog = fog_before(edge);
#endif
    return output;
}
#else
[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    VertexOutput output;
    output.position = mul(frame.view_projection, float4(input.position, 1.0));
    output.uv = input.uv;
    output.color = input.color;
#if defined(DREAM_FOG)
    output.fog = fog_before(input.position);
#endif
    return output;
}
#endif

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    float4 shade;
    if (constants.settings.x > 0.5) {
        shade = trail_texture.Sample(input.uv);
    } else {
        // Brightest along the middle, fading smoothly to nothing at both edges.
        const float edge = saturate(1.0 - abs(input.uv.y * 2.0 - 1.0));
        shade = float4(1.0, 1.0, 1.0, edge * edge * (3.0 - 2.0 * edge));
    }
    const float4 color = input.color * shade;
    const float alpha = saturate(color.a);
#if defined(DREAM_FOG)
    // An additive one covers nothing, so the fog only dims it.
    const float coverage = constants.settings.y > 0.5 ? 0.0 : alpha;
    return float4(fogged(half3(color.rgb * alpha), coverage, input.fog), coverage);
#else
    return float4(color.rgb * alpha, constants.settings.y > 0.5 ? 0.0 : alpha);
#endif
}
