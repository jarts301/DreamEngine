// Where the fog gathers, for the 'forward_hd' renderer (ADR 0186): in patches that drift, and in
// places of its own. Included after `fog`. Not a shader of its own.

// A value from 0 to 1 for a corner of a grid that repeats every 256 cells. With whole numbers, so
// that every graphics card finds the same.
float corner_value(int3 cell) {
    const uint3 c = uint3(cell & 255);
    uint h = c.x * 0x8da6b343u ^ c.y * 0xd8163841u ^ c.z * 0xcb1ab31fu;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    h ^= h >> 15;
    // No more than a half holds, which OpenGL ES makes of it.
    return float((h >> 8) & 1023u) / 1023.0;
}

// Those values, blended between the corners.
float smooth_value(float3 place) {
    const float3 low = floor(place);
    const int3 cell = int3(low);
    const float3 t = place - low;
    const float3 s = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    const float a = lerp(corner_value(cell), corner_value(cell + int3(1, 0, 0)), s.x);
    const float b = lerp(corner_value(cell + int3(0, 1, 0)), corner_value(cell + int3(1, 1, 0)), s.x);
    const float c = lerp(corner_value(cell + int3(0, 0, 1)), corner_value(cell + int3(1, 0, 1)), s.x);
    const float d = lerp(corner_value(cell + int3(0, 1, 1)), corner_value(cell + int3(1, 1, 1)), s.x);
    return lerp(lerp(a, b, s.y), lerp(c, d, s.y), s.z);
}

// How much of the fog there is at a place, against an even one: 1 on the whole, less between
// patches and more in them. `drift` is how far they have moved, and in w, 1 over their size.
float gathered(float3 world, float4 drift, float patchiness) {
    if (patchiness <= 0.0) {
        return 1.0;
    }
    const float3 place = (world - drift.xyz) * drift.w;
    const float value = smooth_value(place) * 0.57 + smooth_value(place * 2.0 + 17.3) * 0.29 +
                        smooth_value(place * 4.0 + 41.7) * 0.14;
    return lerp(1.0, smoothstep(0.32, 0.72, value) * 2.0, patchiness);
}

// Adds the patches at a place to the fog there: its color times its density, and in w its density.
float4 with_patches(float4 here, float3 world) {
    const int count = int(fog.gathers.y + 0.5);
    for (int index = 0; index < count; ++index) {
        const int base = index * 6;
        const float4 at = float4(world, 1.0);
        // From -1 to 1 inside.
        const float3 inside = 2.0 * float3(dot(fog.patches[base], at), dot(fog.patches[base + 1], at),
                                           dot(fog.patches[base + 2], at));
        const float4 shape = fog.patches[base + 4];
        const float3 out_to = abs(inside);
        const float away =
            shape.y > 0.5 ? length(inside) : max(out_to.x, max(out_to.y, out_to.z));
        if (away >= 1.0) {
            continue;
        }
        const float4 color = fog.patches[base + 3];
        const float share = smoothstep(0.0, max(shape.x, 0.001), 1.0 - away);
        const float density =
            color.w * share * gathered(world, fog.patches[base + 5], shape.z);
        here += float4(color.rgb * density, density);
    }
    return here;
}
