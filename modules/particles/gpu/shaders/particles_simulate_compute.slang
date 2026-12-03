// Moves one emitter's particles on the GPU (ADR 0066), one thread for each of its slots: the
// newborn are given off, the living age and move as the CPU module moves them (ADR 0038, 0054,
// 0055), the dead go, and each slot's instance is written for the renderer to draw, its size 0
// when the slot is empty.
//
// Slots are taken in turn, as a ring: the CPU says which run of them this step's newborn take.

struct Uniforms {
    // From the emitter's space to the world's.
    float4x4 transform;
    // x: how far to move the living, in seconds. y: over how many seconds before now the first
    // `counts.w` newborn were born, spread evenly. z and w: unused.
    float4 timing;
    // x: the emitter's slots. y: the first newborn's slot. z: how many are born. w: how many of
    // those are spread over timing.y; the rest are born now.
    uint4 counts;
    // x: 1 to empty every slot first. y: the emitter's seed. z: the first newborn's number, counted
    // from the emitter's start, for its random values. w: unused.
    uint4 flags;
};

[[vk::binding(0, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b0);

// Each slot's state, three elements: its position and age; its velocity and lifetime, 0 when
// empty; its size at birth, rotation, spin and first flipbook frame.
[[vk::binding(10, 0)]]
RWStructuredBuffer<float4> state : register(u0);
// Each slot's instance, four elements, as particles.slang reads them.
[[vk::binding(11, 0)]]
RWStructuredBuffer<float4> instances : register(u1);
// The emitter's settings, as gpu_particle_system.cpp writes them.
[[vk::binding(12, 0)]]
RWStructuredBuffer<float4> settings : register(u2);

static const uint k_color_curve = 10;
static const uint k_alpha_curve = 18;
static const uint k_size_curve = 22;
static const uint k_speed_curve = 26;
static const float k_two_pi = 6.2831853;

// The same small generator as the CPU module's, seeded for each particle by its number.
struct Random {
    uint state;

    [mutating]
    float next() {
        state = state * 747796405u + 2891336453u;
        uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
        word = (word >> 22u) ^ word;
        return float(word >> 8u) * (1.0 / 16777216.0);
    }

    [mutating]
    float between(float2 range) {
        return range.x + (range.y - range.x) * next();
    }

    [mutating]
    float3 unit_vector() {
        const float z = 2.0 * next() - 1.0;
        const float angle = k_two_pi * next();
        const float across = sqrt(max(0.0, 1.0 - z * z));
        return float3(across * cos(angle), across * sin(angle), z);
    }
};

// A curve of single values, keys two to an element, at `t` from 0 to 1.
float sample_curve(uint first, uint count, float t) {
    float2 previous = settings[first].xy;
    if (t <= previous.x) {
        return previous.y;
    }
    for (uint index = 1; index < count; ++index) {
        const float4 pair = settings[first + index / 2];
        const float2 key = (index % 2) == 0 ? pair.xy : pair.zw;
        if (t <= key.x) {
            const float span = key.x - previous.x;
            const float along = span > 0.0 ? (t - previous.x) / span : 1.0;
            return lerp(previous.y, key.y, along);
        }
        previous = key;
    }
    return previous.y;
}

// The color curve, a key an element: time, red, green, blue.
float3 sample_colors(uint count, float t) {
    float4 previous = settings[k_color_curve];
    if (t <= previous.x) {
        return previous.yzw;
    }
    for (uint index = 1; index < count; ++index) {
        const float4 key = settings[k_color_curve + index];
        if (t <= key.x) {
            const float span = key.x - previous.x;
            const float along = span > 0.0 ? (t - previous.x) / span : 1.0;
            return lerp(previous.yzw, key.yzw, along);
        }
        previous = key;
    }
    return previous.yzw;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void compute_main(uint3 thread : SV_DispatchThreadID) {
    const uint slots = uniforms.counts.x;
    const uint slot = thread.x;
    if (slot >= slots) {
        return;
    }
    // The emitter's settings.
    const float4 gravity_drag = settings[0];
    const float4 start_color = settings[1];
    const float4 end_color = settings[2];
    const float4 extents_cone = settings[3];
    const float4 lifetime_speed = settings[4];
    const float4 size_rotation = settings[5];
    const float4 spin_end_local = settings[6];
    const float4 frames = settings[7];
    const float4 kinds = settings[8];
    const float4 curves = settings[9];
    const bool local_space = spin_end_local.w > 0.5;
    const uint frame_count = uint(frames.z + 0.5);

    float4 position_age = state[slot * 3];
    float4 velocity_lifetime = state[slot * 3 + 1];
    float4 shape_turn = state[slot * 3 + 2];
    if (uniforms.flags.x != 0) {
        velocity_lifetime.w = 0.0;
    }

    const uint newborn = (slot + slots - uniforms.counts.y) % slots;
    const float step = uniforms.timing.x;
    if (newborn < uniforms.counts.z) {
        // Born now, from where the emitter is, as the CPU module gives them off.
        Random random = { (uniforms.flags.y * 2654435761u + 1u) ^
                          ((uniforms.flags.z + newborn) * 2246822519u) };
        random.next();
        const uint shape = uint(kinds.y + 0.5);
        float3 position = float3(0.0, 0.0, 0.0);
        float3 direction = float3(0.0, 1.0, 0.0);
        if (shape == 0) {
            direction = random.unit_vector();
        } else if (shape == 1) {
            direction = random.unit_vector();
            position = direction * (extents_cone.x * pow(random.next(), 1.0 / 3.0));
        } else if (shape == 2) {
            position = float3((2.0 * random.next() - 1.0) * extents_cone.x,
                              (2.0 * random.next() - 1.0) * extents_cone.y,
                              (2.0 * random.next() - 1.0) * extents_cone.z);
            direction = random.unit_vector();
        } else {
            const float radius = extents_cone.x * sqrt(random.next());
            const float around = k_two_pi * random.next();
            position = float3(radius * cos(around), 0.0, radius * sin(around));
            const float cos_angle = 1.0 - random.next() * (1.0 - cos(extents_cone.w));
            const float sin_angle = sqrt(max(0.0, 1.0 - cos_angle * cos_angle));
            const float turn = k_two_pi * random.next();
            direction = float3(sin_angle * cos(turn), cos_angle, sin_angle * sin(turn));
        }
        float3 velocity = direction * random.between(lifetime_speed.zw);
        if (!local_space) {
            position = mul(uniforms.transform, float4(position, 1.0)).xyz;
            velocity = mul(uniforms.transform, float4(velocity, 0.0)).xyz;
        }
        const float lifetime = random.between(lifetime_speed.xy);
        const float size = random.between(size_rotation.xy);
        float rotation = random.between(size_rotation.zw);
        const float spin = random.between(spin_end_local.xy);
        float start_frame = 0.0;
        if (kinds.x > 0.5 && frame_count > 0) {
            start_frame = float(min(uint(random.next() * float(frame_count)), frame_count - 1));
        }
        // Those born over the step spread along their way, the earliest oldest.
        float age = 0.0;
        const uint spread = uniforms.counts.w;
        if (newborn < spread && uniforms.timing.y > 0.0 && spread > 1) {
            age = uniforms.timing.y * (float(spread - 1 - newborn) + 0.5) / float(spread);
            position += velocity * age;
            rotation += spin * age;
        }
        position_age = float4(position, age);
        velocity_lifetime = float4(velocity, lifetime);
        shape_turn = float4(size, rotation, spin, start_frame);
    } else if (velocity_lifetime.w > 0.0) {
        // The living move on, and the old die.
        position_age.w += step;
        if (position_age.w >= velocity_lifetime.w) {
            velocity_lifetime.w = 0.0;
        } else {
            const float keep = exp(-gravity_drag.w * step);
            velocity_lifetime.xyz = (velocity_lifetime.xyz + gravity_drag.xyz * step) * keep;
            const uint speed_keys = uint(curves.y + 0.5);
            const float pace =
                speed_keys > 0
                    ? sample_curve(k_speed_curve, speed_keys,
                                   min(position_age.w / velocity_lifetime.w, 1.0))
                    : 1.0;
            position_age.xyz += velocity_lifetime.xyz * (pace * step);
            shape_turn.y += shape_turn.z * step;
        }
    }
    state[slot * 3] = position_age;
    state[slot * 3 + 1] = velocity_lifetime;
    state[slot * 3 + 2] = shape_turn;

    // What the renderer draws: nothing of an empty slot.
    if (velocity_lifetime.w <= 0.0) {
        instances[slot * 4] = float4(0.0, 0.0, 0.0, 0.0);
        instances[slot * 4 + 1] = float4(0.0, 0.0, 0.0, 0.0);
        instances[slot * 4 + 2] = float4(1.0, 0.0, 0.0, 0.0);
        instances[slot * 4 + 3] = float4(0.0, 0.0, 1.0, 1.0);
        return;
    }
    const float t = clamp(position_age.w / velocity_lifetime.w, 0.0, 1.0);
    float4 color = lerp(start_color, end_color, t);
    const uint color_keys = uint(kinds.z + 0.5);
    if (color_keys > 0) {
        color.rgb = sample_colors(color_keys, t);
    }
    const uint alpha_keys = uint(kinds.w + 0.5);
    if (alpha_keys > 0) {
        color.a = sample_curve(k_alpha_curve, alpha_keys, t);
    }
    const uint size_keys = uint(curves.x + 0.5);
    const float grown = size_keys > 0 ? sample_curve(k_size_curve, size_keys, t)
                                      : 1.0 + (spin_end_local.z - 1.0) * t;
    // Its flipbook frame: at the emitter's rate, looping, or once over its life without one.
    uint frame = 0;
    if (frame_count > 1) {
        const uint played = frames.w > 0.0 ? uint(position_age.w * frames.w)
                                           : min(uint(t * float(frame_count)), frame_count - 1);
        frame = (uint(shape_turn.w + 0.5) + played) % frame_count;
    }
    const uint columns = max(uint(frames.x + 0.5), 1u);
    const uint rows = max(uint(frames.y + 0.5), 1u);
    const float2 frame_size = float2(1.0 / float(columns), 1.0 / float(rows));
    const float2 cell = float2(float(frame % columns), float(frame / columns));
    const float3 world = local_space ? mul(uniforms.transform, float4(position_age.xyz, 1.0)).xyz
                                     : position_age.xyz;
    instances[slot * 4] = float4(world, shape_turn.x * grown);
    instances[slot * 4 + 1] = color;
    instances[slot * 4 + 2] = float4(cos(shape_turn.y), sin(shape_turn.y), 0.0, 0.0);
    instances[slot * 4 + 3] = float4(cell * frame_size, (cell + 1.0) * frame_size);
}
