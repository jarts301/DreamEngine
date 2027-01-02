// Rays through the scene, and what they hit (ADR 0200, 0202). Included by the shaders that trace
// them, after screen.slang; not a shader of its own.

[[vk::binding(21, 0)]]
RaytracingAccelerationStructure ray_scene : register(t21);

// As rhi::k_ray_surface_set lays it out. forward_renderer.cpp's prepare_rays fills what is the
// renderer's own: `textures` are the base color, the normal map, metallic and roughness, and the
// emission; `values` are the base color; the emission, with the alpha cutoff; and metallic,
// roughness, the normal map's scale, and which of those textures there are, as its MaterialFeature.
struct RaySurface {
    // renderer::MeshVertex up to its tangent, `stride` numbers apart.
#if defined(DREAM_SPIRV)
    float* vertices;
    uint* indices;
#else
    // Which of `ray_buffers` they are in, as HLSL has no pointers, and the first of the indices.
    uint vertices;
    uint indices;
    uint first_index;
    uint padding;
#endif
    uint4 textures;
    uint stride;
    uint unused[3];
    float4 values[3];
};

[[vk::binding(0, 1)]]
StructuredBuffer<RaySurface> ray_surfaces : register(t0, space1);
[[vk::binding(1, 1)]]
SamplerState ray_sampler : register(s0, space1);
[[vk::binding(2, 1)]]
Texture2D<float4> ray_textures[] : register(t0, space2);

#if defined(DREAM_SPIRV)
float ray_number(RaySurface surface, uint at) {
    return surface.vertices[at];
}

uint ray_index(RaySurface surface, uint at) {
    return surface.indices[at];
}
#else
ByteAddressBuffer ray_buffers[] : register(t0, space3);

float ray_number(RaySurface surface, uint at) {
    return asfloat(ray_buffers[NonUniformResourceIndex(surface.vertices)].Load(at * 4));
}

uint ray_index(RaySurface surface, uint at) {
    return ray_buffers[NonUniformResourceIndex(surface.indices)].Load(
        (surface.first_index + at) * 4);
}
#endif

// Which rays hit a part: those that look for shadows, and those that look for what is seen.
static const uint k_ray_shadow = 1;
static const uint k_ray_sight = 2;

static const float k_two_pi = 6.2831853;

float4 ray_texture(uint which, float2 uv, float level) {
    return ray_textures[NonUniformResourceIndex(which)].SampleLevel(ray_sampler, uv, level);
}

// The same at the level that suits a ray's width, `level` being the one for a texture of one texel.
float4 ray_texture_wide(uint which, float2 uv, float level) {
    uint width;
    uint height;
    ray_textures[NonUniformResourceIndex(which)].GetDimensions(width, height);
    return ray_texture(which, uv, max(level + 0.5 * log2(float(width) * float(height)), 0.0));
}

float2 ray_uv(RaySurface surface, uint vertex) {
    const uint at = vertex * surface.stride + 6;
    return float2(ray_number(surface, at), ray_number(surface, at + 1));
}

// Whether a part with holes is solid where a ray meets it.
bool solid_there(uint instance, uint triangle, float2 across) {
    const RaySurface surface = ray_surfaces[instance];
    const float2 uv = ray_uv(surface, ray_index(surface, triangle * 3)) * (1.0 - across.x - across.y) +
                      ray_uv(surface, ray_index(surface, triangle * 3 + 1)) * across.x +
                      ray_uv(surface, ray_index(surface, triangle * 3 + 2)) * across.y;
    return ray_texture(surface.textures.x, uv, 0.0).a * surface.values[0].a >= surface.values[1].a;
}

// Whether nothing that casts shadows is in the way.
bool reaches(float3 from, float3 way, float far) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = 0.0;
    ray.TMax = far;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(ray_scene, RAY_FLAG_NONE, k_ray_shadow, ray);
    while (query.Proceed()) {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            solid_there(query.CandidateInstanceIndex(), query.CandidatePrimitiveIndex(),
                        query.CandidateTriangleBarycentrics())) {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    return query.CommittedStatus() == COMMITTED_NOTHING;
}

// Two directions across another: Duff and others'.
void axes_across(float3 way, out float3 right, out float3 up) {
    const float side = way.z >= 0.0 ? 1.0 : -1.0;
    const float a = -1.0 / (side + way.z);
    const float b = way.x * way.y * a;
    right = float3(1.0 + side * way.x * way.x * a, side * b, -side * way.x);
    up = float3(b, side + way.y * way.y * a, -way.y);
}

// Off a surface by more than depth's own steps.
float3 off_surface(float3 world, float3 normal, float distance) {
    return world + normal * (0.002 + distance * 0.001);
}

// Where a ray meets the scene, and the surface there.
struct RayHit {
    bool any;
    float distance;
    float3 position;
    // The triangle's own normal, and the surface's with its normal map, both on the side it was met.
    float3 facing;
    float3 normal;
    float3 base_color;
    float3 emissive;
    float metallic;
    float roughness;
};

// The first thing that `way` meets. `spread` is how wide the ray is, for each meter it goes, by
// which textures are read blurred. `sides_only` leaves out the color and emission.
RayHit first_hit(float3 from, float3 way, float far, float spread, bool sides_only) {
    RayHit hit;
    hit.any = false;
    hit.distance = far;
    hit.position = from + way * far;
    hit.facing = -way;
    hit.normal = -way;
    hit.base_color = float3(0.0, 0.0, 0.0);
    hit.emissive = float3(0.0, 0.0, 0.0);
    hit.metallic = 0.0;
    hit.roughness = 1.0;

    RayDesc ray;
    ray.Origin = from;
    ray.Direction = way;
    ray.TMin = 0.0;
    ray.TMax = far;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(ray_scene, RAY_FLAG_NONE, k_ray_sight, ray);
    while (query.Proceed()) {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            solid_there(query.CandidateInstanceIndex(), query.CandidatePrimitiveIndex(),
                        query.CandidateTriangleBarycentrics())) {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    if (query.CommittedStatus() == COMMITTED_NOTHING) {
        return hit;
    }

    const RaySurface surface = ray_surfaces[query.CommittedInstanceIndex()];
    const uint first = query.CommittedPrimitiveIndex() * 3;
    const float2 across = query.CommittedTriangleBarycentrics();
    const float3 shares = float3(1.0 - across.x - across.y, across);
    const float3x4 to_world = query.CommittedObjectToWorld3x4();
    const float3x4 to_model = query.CommittedWorldToObject3x4();
    float3 corners[3];
    float2 uvs[3];
    float3 normal = float3(0.0, 0.0, 0.0);
    float4 tangent = float4(0.0, 0.0, 0.0, 0.0);
    for (int corner = 0; corner < 3; ++corner) {
        const uint at = ray_index(surface, first + corner) * surface.stride;
        corners[corner] = mul(to_world, float4(ray_number(surface, at), ray_number(surface, at + 1),
                                               ray_number(surface, at + 2), 1.0));
        uvs[corner] = float2(ray_number(surface, at + 6), ray_number(surface, at + 7));
        normal += float3(ray_number(surface, at + 3), ray_number(surface, at + 4),
                         ray_number(surface, at + 5)) *
                  shares[corner];
        tangent += float4(ray_number(surface, at + 8), ray_number(surface, at + 9),
                          ray_number(surface, at + 10), ray_number(surface, at + 11)) *
                   shares[corner];
    }
    const float2 uv = uvs[0] * shares.x + uvs[1] * shares.y + uvs[2] * shares.z;
    const float3 square = cross(corners[1] - corners[0], corners[2] - corners[0]);
    const float area = max(length(square), 1e-12);

    hit.any = true;
    hit.distance = query.CommittedRayT();
    hit.position = from + way * hit.distance;
    hit.facing = square / area;
    hit.facing = dot(hit.facing, way) > 0.0 ? -hit.facing : hit.facing;
    // The model's normals go by its inverse, transposed.
    normal = mul(normal, float3x3(to_model[0].xyz, to_model[1].xyz, to_model[2].xyz));
    normal = dot(normal, normal) > 1e-12 ? normalize(normal) : hit.facing;
    hit.normal = dot(normal, hit.facing) < 0.0 ? -normal : normal;

    // How many texels the ray's width covers, over a texture of one: the level adds its size.
    const float2 along = uvs[1] - uvs[0];
    const float2 beside = uvs[2] - uvs[0];
    const float texels = abs(along.x * beside.y - along.y * beside.x);
    const float wide = spread * hit.distance / max(abs(dot(hit.facing, way)), 0.1);
    const float level = 0.5 * log2(max(texels / area, 1e-12)) + log2(max(wide, 1e-6));
    const uint features = uint(surface.values[2].w + 0.5);
    if ((features & 1) != 0 && dot(tangent.xyz, tangent.xyz) > 1e-12) {
        const float3 turned = mul(to_world, float4(tangent.xyz, 0.0));
        const float mirrored =
            determinant(float3x3(to_world[0].xyz, to_world[1].xyz, to_world[2].xyz)) < 0.0 ? -1.0
                                                                                           : 1.0;
        const float3 t = normalize(turned - normal * dot(normal, turned));
        const float3 b = cross(normal, t) * (tangent.w * mirrored < 0.0 ? -1.0 : 1.0);
        float3 mapped = ray_texture_wide(surface.textures.y, uv, level).xyz * 2.0 - 1.0;
        mapped.xy *= surface.values[2].z;
        const float3 tilted = normalize(t * mapped.x + b * mapped.y + normal * mapped.z);
        hit.normal = dot(normal, hit.facing) < 0.0 ? -tilted : tilted;
    }
    hit.metallic = surface.values[2].x;
    hit.roughness = surface.values[2].y;
    if ((features & 2) != 0) {
        const float4 mapped = ray_texture_wide(surface.textures.z, uv, level);
        hit.metallic *= mapped.b;
        hit.roughness *= mapped.g;
    }
    hit.metallic = saturate(hit.metallic);
    hit.roughness = clamp(hit.roughness, 0.045, 1.0);
    if (!sides_only) {
        hit.base_color = ray_texture_wide(surface.textures.x, uv, level).rgb * surface.values[0].rgb;
        if ((features & 8) != 0) {
            hit.emissive = ray_texture_wide(surface.textures.w, uv, level).rgb * surface.values[1].rgb;
        }
    }
    return hit;
}
