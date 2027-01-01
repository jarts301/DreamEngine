// Chooses which copies of a crowd a view draws, such as the camera's or a shadow's, and how simple
// each may be (ADR 0191). One thread for each copy in the cells the renderer found in view: it leaves
// out what is outside of the view or too far away, and writes the rest as the instances that
// hd_forward.slang, hd_prepass.slang and the shadows' shaders read, counting them for the draws.

struct Uniforms {
    // What the view sees: inside, dot(plane.xyz, p) + plane.w is 0 or more.
    float4 planes[6];
    // xyz: the camera. w: how far from it copies are drawn.
    float4 eye;
    // xyz: the middle of a ball around the part, in the model's space. w: its radius.
    float4 ball;
    // How far away, in the model's sizes, each simpler version starts, and in w, over how many
    // meters copies shrink away at the end of their reach.
    float4 simpler_from;
    // Each version's first instance, and how many there is room for.
    uint4 firsts;
    uint4 rooms;
    // x: the first version's draw. y: how many versions. z: 1 to write the first pass's instances
    // too. w: how many copies this run looks at.
    uint4 run;
    float4 base_color;
    float4 material;
    float4 emissive;
    // The material shader's four numbers.
    float4 values;
    // x: the alpha cutoff. y: the base color's alpha as hd_prepass.slang reads it.
    float4 more;
    // Two cells in each: their first copy, and how many they have.
    uint4 cells[14];
};

[[vk::binding(0, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b0);

// Two elements a copy: its position and scale; its turn's x, y and z, and its shade.
[[vk::binding(10, 0)]]
RWStructuredBuffer<float4> copies : register(u0);
// Half of an rhi::DrawIndexedArguments, whose first half counts the instances. Its numbers are apart,
// not a uint4, since Metal can't count in one number of a vector.
struct HalfDraw {
    uint index_count;
    uint instance_count;
    uint first_index;
    int vertex_offset;
};

// Two elements a draw.
[[vk::binding(11, 0)]]
RWStructuredBuffer<HalfDraw> draws : register(u1);
// Ten elements an instance, as forward_renderer.cpp's InstanceData.
[[vk::binding(12, 0)]]
RWStructuredBuffer<float4> instances : register(u2);
[[vk::binding(13, 0)]]
RWStructuredBuffer<float4> first_pass : register(u3);

[shader("compute")]
[numthreads(64, 1, 1)]
void compute_main(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= uniforms.run.w) {
        return;
    }
    // Which copy is this thread's. It goes through all the cells even after it has found it: with a
    // `break`, NVIDIA's Vulkan driver (617.42, on an RTX 5080) lost some of the copies in some views,
    // and whole trees vanished. Other drivers and graphics APIs did not.
    uint copy = 0;
    uint before = 0;
    for (int pair = 0; pair < 14; ++pair) {
        const uint4 cells = uniforms.cells[pair];
        if (thread.x >= before && thread.x < before + cells.y) {
            copy = cells.x + (thread.x - before);
        }
        before += cells.y;
        if (thread.x >= before && thread.x < before + cells.w) {
            copy = cells.z + (thread.x - before);
        }
        before += cells.w;
    }

    const float4 place = copies[copy * 2];
    const float4 turn_shade = copies[copy * 2 + 1];
    const float full = place.w;
    const float distance = length(place.xyz - uniforms.eye.xyz);
    if (distance >= uniforms.eye.w || full <= 0.0) {
        return;
    }
    const float scale =
        full * saturate((uniforms.eye.w - distance) / max(uniforms.simpler_from.w, 1e-4));

    const float3 q = turn_shade.xyz;
    const float w = sqrt(max(1.0 - dot(q, q), 0.0));
    const float3 x = float3(1.0 - 2.0 * (q.y * q.y + q.z * q.z), 2.0 * (q.x * q.y + w * q.z),
                            2.0 * (q.x * q.z - w * q.y));
    const float3 y = float3(2.0 * (q.x * q.y - w * q.z), 1.0 - 2.0 * (q.x * q.x + q.z * q.z),
                            2.0 * (q.y * q.z + w * q.x));
    const float3 z = float3(2.0 * (q.x * q.z + w * q.y), 2.0 * (q.y * q.z - w * q.x),
                            1.0 - 2.0 * (q.x * q.x + q.y * q.y));

    const float3 middle = place.xyz + (x * uniforms.ball.x + y * uniforms.ball.y +
                                       z * uniforms.ball.z) * scale;
    const float radius = uniforms.ball.w * scale;
    // How far inside the closest side of the view it is.
    float inside = radius;
    for (int plane = 0; plane < 6; ++plane) {
        inside = min(inside, dot(uniforms.planes[plane].xyz, middle) + uniforms.planes[plane].w);
    }
    if (inside < -radius) {
        return;
    }

    // As the renderer finds for a cell which versions it may need, so that there is room for them.
    const float sizes_away = distance / full - uniforms.ball.w;
    uint version = 0;
    if (uniforms.run.y > 1 && sizes_away >= uniforms.simpler_from.x) {
        version = 1;
    }
    if (uniforms.run.y > 2 && sizes_away >= uniforms.simpler_from.y) {
        version = 2;
    }
    if (uniforms.run.y > 3 && sizes_away >= uniforms.simpler_from.z) {
        version = 3;
    }
    uint first = uniforms.firsts.x;
    uint room = uniforms.rooms.x;
    if (version == 1) {
        first = uniforms.firsts.y;
        room = uniforms.rooms.y;
    } else if (version == 2) {
        first = uniforms.firsts.z;
        room = uniforms.rooms.z;
    } else if (version == 3) {
        first = uniforms.firsts.w;
        room = uniforms.rooms.w;
    }

    const uint draw = (uniforms.run.x + version) * 2;
    uint at = 0;
    InterlockedAdd(draws[draw].instance_count, 1, at);
    if (at >= room) {
        // It never should, and then the count goes back to what there is.
        uint unused = 0;
        InterlockedAdd(draws[draw].instance_count, 0xFFFFFFFF, unused);
        return;
    }

    const float inverse = 1.0 / max(scale, 1e-6);
    const float4 model_x = float4(x * scale, 0.0);
    const float4 model_y = float4(y * scale, uniforms.values.z);
    const float4 model_z = float4(z * scale, uniforms.values.w);
    const float4 normal_x = float4(x * inverse, uniforms.more.x);
    const float4 normal_y = float4(y * inverse, uniforms.values.x);
    const float4 normal_z = float4(z * inverse, uniforms.values.y);
    const uint to = (first + at) * 10;
    instances[to] = model_x;
    instances[to + 1] = model_y;
    instances[to + 2] = model_z;
    instances[to + 3] = float4(place.xyz, 1.0);
    instances[to + 4] = normal_x;
    instances[to + 5] = normal_y;
    instances[to + 6] = normal_z;
    instances[to + 7] = float4(uniforms.base_color.rgb * turn_shade.w, uniforms.base_color.a);
    instances[to + 8] = uniforms.material;
    instances[to + 9] = uniforms.emissive;
    if (uniforms.run.z != 0) {
        first_pass[to] = model_x;
        first_pass[to + 1] = model_y;
        first_pass[to + 2] = model_z;
        first_pass[to + 3] = float4(place.xyz, uniforms.more.y);
        // Where it was a frame ago, which is where it is, as rows.
        first_pass[to + 4] = float4(model_x.x, model_y.x, model_z.x, place.x);
        first_pass[to + 5] = float4(model_x.y, model_y.y, model_z.y, place.y);
        first_pass[to + 6] = float4(model_x.z, model_y.z, model_z.z, place.z);
        first_pass[to + 7] = normal_x;
        first_pass[to + 8] = normal_y;
        first_pass[to + 9] = normal_z;
    }
}
