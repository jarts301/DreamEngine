// The game's material shader, for forward.slang when the build compiles it for one (ADR 0143), and
// what interfaces/renderer's dream/material.slang asks of the renderer. Not a shader of its own.

// Read where the material has them, as for the standard surface. A missing texture reads as white,
// except the normal map, which reads as flat.
float4 base_color_map(float2 uv) {
    return DREAM_SAMPLE(base_color_texture, uv);
}

float3 normal_map(float2 uv) {
    return DREAM_SAMPLE(normal_texture, uv).xyz * 2.0 - 1.0;
}

float2 metallic_roughness_map(float2 uv) {
    return DREAM_SAMPLE(metallic_roughness_texture, uv).bg;
}

float occlusion_map(float2 uv) {
    return DREAM_SAMPLE(occlusion_texture, uv).r;
}

float3 emissive_map(float2 uv) {
    return DREAM_SAMPLE(emissive_texture, uv).rgb;
}

float3 sun_direction() {
    return frame.direction_to_light.xyz;
}

float3 sun_color() {
    return frame.light_color_and_ambient.rgb;
}

float3 camera_position() {
    return frame.camera_position.xyz;
}

// In a namespace of its own, so a game's functions can have the names of the renderer's. The build
// makes this file, which includes the game's.
namespace game {
#include "dream_material_source.slang"
}
