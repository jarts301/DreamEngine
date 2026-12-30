// The environment drawn behind the scene (ADR 0040), as its sharpest level, with one triangle
// covering the window, at the far end of depth: drawn after opaque surfaces, it is only shaded
// where none is, which matters on phones. Output is linear, into the HDR target or the window.

#if defined(DREAM_FOG)
// The start of the renderer's frame block; see forward.slang.
struct FrameUniforms {
    float4x4 view_projection;
    float4 camera_position;
    float4 direction_to_light;
    float4 light_color_and_ambient;
    // The scene's fog, in the scene's passes: see fog.slang.
    float4x4 light_view_projection;
};

[[vk::binding(0, 0)]]
ConstantBuffer<FrameUniforms> frame : register(b0);
#endif

#include "environment.slang"
#if defined(DREAM_FOG)
#include "fog.slang"
#endif

struct SkyConstants {
    // From clip space to world space: the inverse of the camera's view-projection, as columns.
    float4 clip_to_world[4];
    // The camera's position, and in w the square of the sun's half width, in radians (ADR 0185).
    float4 eye;
    // x: the environment's intensity. z and w: its rotation's cosine and sine.
    float4 environment;
    // The way to the sun, and how bright its disc is.
    float4 to_sun;
    float4 sun_light;
};

[[vk::push_constant]]
ConstantBuffer<SkyConstants> constants : register(b1);

struct VertexInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 clip : TEXCOORD0;
};

[shader("vertex")]
VertexOutput vertex_main(VertexInput input) {
    VertexOutput output;
    output.position = float4(input.position, 0.99999, 1.0);
    output.clip = input.position;
    return output;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float4 clip = float4(input.clip, 1.0, 1.0);
    const float4 world = constants.clip_to_world[0] * clip.x + constants.clip_to_world[1] * clip.y +
                         constants.clip_to_world[2] * clip.z + constants.clip_to_world[3] * clip.w;
    const float3 direction = world.xyz / world.w - constants.eye.xyz;
    float3 light =
        environment_light(direction, constants.environment.zw, 0.0) * constants.environment.x;
    if (constants.eye.w > 0.0) {
        // By the way between the two, as cosines this near 1 are too coarse.
        const float3 off = normalize(direction) - constants.to_sun.xyz;
        light += constants.sun_light.rgb *
                 (1.0 - smoothstep(0.7 * constants.eye.w, constants.eye.w, dot(off, off)));
    }
#if defined(DREAM_FOG)
    // The fog (ADR 0146), as before something as far as the camera sees, so what is furthest away
    // meets the sky at the horizon. Overhead it may cover less.
    const float3 toward = normalize(direction);
    const float below = 1.0 - saturate(toward.y);
    const float cover = lerp(fog_sky().y, 1.0, below * below * below * below);
    float4 fog = float4(fog_light(toward), fog_amount(toward * fog_sky().x) * cover);
#if defined(DREAM_HD)
    if (fog_sky().z > 0.0) {
        fog = fog_in_volume(toward * fog_sky().x, cover);
    }
#endif
    return float4(fogged(half3(light), 1.0, fog), 1.0);
#else
    return float4(light, 1.0);
#endif
}
