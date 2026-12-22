// What a game's material shader is written against (ADR 0143). A material shader changes the
// renderer module's standard surface at up to three points, and leaves the lighting, the shadows,
// instancing and skinning to it. docs/guides/material-shaders.md explains writing one.
//
//     struct Parameters {
//         [Default(0.15)] float strength;
//     };
//     #include "dream/material.slang"
//
//     struct Material : IMaterial {
//         static override void move_vertex(inout MaterialVertex v) {
//             v.position.x += sin(time() + v.origin.x) * parameters().strength * v.color.r;
//         }
//     };
//
// `Parameters` comes first, as this file places it in memory. Each parameter is a float, float2,
// float3 or float4, and the build records where each is. It may be empty.
//
// Any renderer module can take the same shaders: it includes `dream_material_source.slang`, which
// the build makes for each of the game's, calls `Material`'s functions, and defines the functions
// listed at the end of this file.

// A vertex, after the skeleton has moved it, if it has one.
struct MaterialVertex {
    // In the model's space, in meters before the entity's own scale.
    float3 position;
    float3 normal;
    float3 tangent;
    // Texture coordinates, which the pixels read every texture with.
    float2 uv;
    // The model's vertex color, such as one painted in Blender. White where it has none, and for
    // parts that a skeleton moves.
    float4 color;
    // Where the entity is in the world, for making copies differ. The same for every vertex.
    float3 origin;
    // The two numbers the game gives this entity, MeshRenderer::entity_values.
    float2 entity_values;
};

// A pixel of the surface.
struct MaterialPixel {
    float2 uv;
    // In the world, in meters.
    float3 position;
    // The mesh's own normal, on the side seen, in the world, before any normal map.
    float3 normal;
    // Along the texture's +U and +V, for placing what a normal map holds. Zero without tangents.
    float3 tangent;
    float3 bitangent;
    // Toward the camera, with length 1. Zero in the shadow passes.
    float3 to_camera;
    float4 color;
    float2 entity_values;
};

// How the pixel looks, as the model's textures and factors say, for `surface` to change.
struct Surface {
    // Linear. The alpha is used as the material's alpha mode says.
    float4 base_color;
    float metallic;
    float roughness;
    // 1 where ambient light arrives in full.
    float occlusion;
    // Light given off, linear, in the units of the sun's intensity.
    float3 emissive;
    // In the world. Needn't have length 1.
    float3 normal;
    // Shows base_color plus emissive as they are, without any light. Set it always or never in one
    // shader where you can: the lighting then isn't even compiled.
    bool unlit;
};

interface IMaterial {
    // Runs for each vertex, in the shadow passes too where the material file has `moves`.
    static void move_vertex(inout MaterialVertex vertex) {}
    // Runs for each pixel before the light. In the shadow passes of cut-out materials it runs for
    // the alpha alone.
    static void surface(MaterialPixel pixel, inout Surface surface) {}
    // Runs for each pixel after the light, on the linear color about to be drawn. A blended
    // surface's is already multiplied by its alpha.
    static void finish(MaterialPixel pixel, Surface surface, inout float3 color) {}
};

struct MaterialBlock {
    // x: seconds.
    float4 clock;
    Parameters values;
};

// The block of rhi::CommandList::set_draw_uniforms (ADR 0036).
[[vk::binding(8, 0)]]
ConstantBuffer<MaterialBlock> material_block : register(b2);

Parameters parameters() {
    return material_block.values;
}

// The app's time in seconds, or the game's own, from Renderer::set_material_time.
float time() {
    return material_block.clock.x;
}

// A direction read from a normal map, turned into the world. The mesh's normal without tangents.
float3 from_tangent_space(MaterialPixel pixel, float3 direction) {
    if (dot(pixel.tangent, pixel.tangent) < 1e-12) {
        return pixel.normal;
    }
    return normalize(pixel.tangent * direction.x + pixel.bitangent * direction.y +
                     pixel.normal * direction.z);
}

// The renderer module defines these, for `surface` and `finish`:
//
//     float4 base_color_map(float2 uv)            linear, with its alpha; white without a texture
//     float3 normal_map(float2 uv)                from -1 to 1, in tangent space; (0, 0, 1) without
//     float2 metallic_roughness_map(float2 uv)    metallic, roughness; 1 without
//     float occlusion_map(float2 uv)              1 without
//     float3 emissive_map(float2 uv)              linear; 1 without
//     float3 sun_direction()                      toward the sun, with length 1
//     float3 sun_color()                          its color times its intensity; 0 without a sun
//     float3 camera_position()                    in the world
